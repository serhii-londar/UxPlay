/**
 *  Copyright (C) 2011-2012  Juho Vähä-Herttua
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *==================================================================
 * modified by fduncanh 2021-2023
 */

#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>

#include "raop_buffer.h"
#include "raop_rtp.h"

#include "crypto.h"
#include "compat.h"
#include "stream.h"
#include "global.h"
#include "utils.h"
#include "byteutils.h"

#define RAOP_BUFFER_LENGTH 256

/* Number of consecutive resend rounds (one per received data packet, so roughly 90/sec for
 * AAC-ELD) to wait on the same missing seqnum before concluding the sender no longer has it
 * (it was flushed on a track skip, or only an empty 8-byte resend response exists) and
 * skipping past it instead of stalling playback forever. ~1s at typical packet rates;
 * normal resends arrive within 1-2 rounds. */
#define RAOP_RESEND_STALL_LIMIT 100

/* Number of consecutive incoming packets rejected as "too late" (seqnum behind the buffer
 * window) before concluding the window itself is desynced from the live stream -- e.g. a
 * FLUSH carried an RTP-Info next_seq that doesn't match the seqnums the sender actually
 * continues with -- and resetting the window to restart at the live position. A few dozen
 * genuinely-late stragglers can arrive right after a real flush (in-flight packets, resent
 * copies), but they can't sustain a run this long; a desynced window rejects everything. */
#define RAOP_LATE_REJECT_LIMIT 50

typedef struct {
    /* Data available */
    int filled;

    uint64_t packet_arrival_time;

    /* RTP header */
    unsigned short seqnum;
    uint32_t rtp_timestamp;

    /* Payload data */
    unsigned int payload_size;
    void *payload_data;
} raop_buffer_entry_t;

struct raop_buffer_s {
    logger_t *logger;
    /* AES CTX used for decryption */
    aes_ctx_t *aes_ctx;

    /* First and last seqnum */
    int is_empty;
    unsigned short first_seqnum;
    unsigned short last_seqnum;

    /* Stall detection: how many resend rounds the head of the buffer has been
     * stuck on the same missing seqnum (see RAOP_RESEND_STALL_LIMIT) */
    unsigned short stalled_seqnum;
    int stall_count;

    /* Window-desync detection: consecutive incoming packets rejected as "too late"
     * (see RAOP_LATE_REJECT_LIMIT) */
    int late_reject_count;

    /* RTP buffer entries */
    raop_buffer_entry_t entries[RAOP_BUFFER_LENGTH];
};

raop_buffer_t *
raop_buffer_init(logger_t *logger,
                 const unsigned char *aeskey,
                 const unsigned char *aesiv)
{
    assert(aeskey);
    assert(aesiv);
    raop_buffer_t *raop_buffer = (raop_buffer_t *) calloc(1, sizeof(raop_buffer_t));
    if (!raop_buffer) {
        return NULL;
    }
    raop_buffer->logger = logger;
    // Need to be initialized internally
    raop_buffer->aes_ctx = aes_cbc_init(aeskey, aesiv, AES_DECRYPT);

    for (int i = 0; i < RAOP_BUFFER_LENGTH; i++) {
        raop_buffer_entry_t *entry = &raop_buffer->entries[i];
        entry->payload_data = NULL;
        entry->payload_size = 0;
    }

    raop_buffer->is_empty = 1;

    return raop_buffer;
}

void
raop_buffer_destroy(raop_buffer_t *raop_buffer)
{
    for (int i = 0; i < RAOP_BUFFER_LENGTH; i++) {
        raop_buffer_entry_t *entry = &raop_buffer->entries[i];
        if (entry->payload_data != NULL) {
            free(entry->payload_data);
        }
    }

    if (raop_buffer) {
        aes_cbc_destroy(raop_buffer->aes_ctx);
        free(raop_buffer);
    }

}

static short
seqnum_cmp(unsigned short s1, unsigned short s2)
{
    return (s1 - s2);
}

int
raop_buffer_decrypt(raop_buffer_t *raop_buffer, unsigned char *data, unsigned char* output, unsigned int payload_size, unsigned int *outputlen)
{
    assert(raop_buffer);
    if (DECRYPTION_TEST) {
        char *str = utils_data_to_string(data,12,12);
        logger_log(raop_buffer->logger, LOGGER_INFO, "encrypted 12 byte header %s", str);
        free(str);
        if (payload_size) {
            str = utils_data_to_string(&data[12],16,16);
            logger_log(raop_buffer->logger, LOGGER_INFO, "len %d before decryption:\n%s", payload_size, str);
            free(str);
        }
    }
    int encryptedlen = payload_size / 16*16;
    memset(output, 0, payload_size);

    aes_cbc_decrypt(raop_buffer->aes_ctx, &data[12], output, encryptedlen);
    aes_cbc_reset(raop_buffer->aes_ctx);

    memcpy(output + encryptedlen, &data[12 + encryptedlen], payload_size - encryptedlen);
    *outputlen = payload_size;
    if (payload_size &&  DECRYPTION_TEST){
        switch (output[0]) {
        case 0x8c:
        case 0x8d:
        case 0x8e:
        case 0x80:
        case 0x81:
        case 0x82:
        case 0x20:
	    break;
        default:
            logger_log(raop_buffer->logger, LOGGER_INFO, "***ERROR AUDIO FRAME  IS NOT AAC_ELD OR ALAC");
	    break;
        }
        if (DECRYPTION_TEST == 2) {
            logger_log(raop_buffer->logger, LOGGER_INFO, "decrypted audio frame, len = %d", *outputlen);
            char *str = utils_data_to_string(output,payload_size,16);
            logger_log(raop_buffer->logger, LOGGER_INFO,"%s",str);
            free(str);
        } else {
            char *str = utils_data_to_string(output,16,16);
            logger_log(raop_buffer->logger, LOGGER_INFO, "%d after  \n%s", payload_size, str);
            free(str);
        }
    }
    return 1;
}

int
raop_buffer_enqueue(raop_buffer_t *raop_buffer, unsigned char *data, unsigned short datalen, int use_seqnum) {
    unsigned char empty_packet_marker[] = { 0x00, 0x68, 0x34, 0x00 };
    assert(raop_buffer);

    /* Check packet data length is valid */
    if (datalen < 12 || datalen > RAOP_PACKET_LEN) {
        return -1;
    }
    /* before time is synchronized, some empty data packets are sent */
    if (datalen == 12 ) {
        return 0;
    }
    int payload_size = datalen - 12;
    /* "no data" packets (sent before time is synchronized, and while the sender's audio
     * source is paused) still consume seqnums.  They must be entered into the buffer as
     * filled entries with an empty payload -- if they are simply discarded, they leave
     * permanent holes that dequeue can never pass and resends can never fill (the sender
     * resends them as no-data packets too), which stalls audio for the rest of the
     * session after any pause/resume. */
    if (datalen == 12 || (datalen == 16 && !memcmp(&data[12], empty_packet_marker, 4))) {
        if (raop_buffer->is_empty) {
            /* don't start the buffer window on silence */
            return 0;
        }
        payload_size = 0;
    }

    /* Get correct seqnum for the packet */
    unsigned short seqnum = 0;
    if (use_seqnum) {
        seqnum = byteutils_get_short_be(data, 2);
    } else {
        seqnum = raop_buffer->first_seqnum;
    }

    /* If this packet is too late, just skip it -- unless "too late" packets are all that's
     * arriving anymore, in which case the buffer window is desynced from the live stream
     * (e.g. a FLUSH set first_seqnum to a next_seq the sender never continued from) and
     * playback would stay silent forever; reset the window and restart at this packet. */
    if (!raop_buffer->is_empty && seqnum_cmp(seqnum, raop_buffer->first_seqnum) < 0) {
        if (++raop_buffer->late_reject_count <= RAOP_LATE_REJECT_LIMIT) {
            return 0;
        }
        logger_log(raop_buffer->logger, LOGGER_INFO,
                   "raop_buffer: window desynced (%d consecutive too-late packets, window at %u), restarting at seqnum %u",
                   raop_buffer->late_reject_count, raop_buffer->first_seqnum, seqnum);
        raop_buffer_flush(raop_buffer, -1);
    }
    raop_buffer->late_reject_count = 0;

    /* Check that there is always space in the buffer, otherwise flush */
    if (seqnum_cmp(seqnum, raop_buffer->first_seqnum + RAOP_BUFFER_LENGTH) >= 0) {
        raop_buffer_flush(raop_buffer, seqnum);
    }

    /* Get entry corresponding our seqnum */
    raop_buffer_entry_t *entry = &raop_buffer->entries[seqnum % RAOP_BUFFER_LENGTH];
    if (entry->filled && seqnum_cmp(entry->seqnum, seqnum) == 0) {
        /* Packet resend, we can safely ignore */
        return 0;
    }

    /* Update the raop_buffer entry header */
    entry->seqnum = seqnum;
    entry->rtp_timestamp = byteutils_get_int_be(data, 4);
    entry->filled = 1;

    entry->payload_data = malloc(payload_size);
    if (datalen == 16 && !memcmp(&data[12], empty_packet_marker, 4)) {
        memcpy(entry->payload_data, &data[12], payload_size);
        entry->payload_size = payload_size;
    } else { 
        raop_buffer_decrypt(raop_buffer, data, entry->payload_data, payload_size, &entry->payload_size);
        assert((int) entry->payload_size <= payload_size);
    }
    
    /* Update the raop_buffer seqnums */
    if (raop_buffer->is_empty) {
        raop_buffer->first_seqnum = seqnum;
        raop_buffer->last_seqnum = seqnum;
        raop_buffer->is_empty = 0;
    }
    if (seqnum_cmp(seqnum, raop_buffer->last_seqnum) > 0) {
        raop_buffer->last_seqnum = seqnum;
    }
    return 1;
}

void *
raop_buffer_dequeue(raop_buffer_t *raop_buffer, unsigned int *length, uint32_t *rtp_timestamp, unsigned short *seqnum, int no_resend) {
    assert(raop_buffer);

    while (1) {
        /* Calculate number of entries in the current buffer */
        short entry_count = seqnum_cmp(raop_buffer->last_seqnum, raop_buffer->first_seqnum)+1;

        /* Cannot dequeue from empty buffer */
        if (raop_buffer->is_empty || entry_count <= 0) {
            return NULL;
        }

        /* Get the first buffer entry for inspection */
        raop_buffer_entry_t *entry = &raop_buffer->entries[raop_buffer->first_seqnum % RAOP_BUFFER_LENGTH];
        if (no_resend) {
            /* If we do no resends, always return the first entry */
        } else if (!entry->filled) {
            /* Check how much we have space left in the buffer */
            if (entry_count < RAOP_BUFFER_LENGTH) {
                /* Return nothing and hope resend gets on time */
                return NULL;
            }
            /* Risk of buffer overrun, return empty buffer */
        }

        /* Update buffer and validate entry */
        raop_buffer->first_seqnum += 1;
        if (!entry->filled) {
            return NULL;
        }
        entry->filled = 0;

        /* Empty "no data" placeholder (sender's audio source paused): nothing to
         * render, keep draining so real audio behind it isn't held up. */
        if (entry->payload_size == 0) {
            continue;
        }

        /* Return entry payload buffer */
        *rtp_timestamp = entry->rtp_timestamp;
        *seqnum = entry->seqnum;
        *length = entry->payload_size;
        entry->payload_size = 0;
        void* data = entry->payload_data;
        entry->payload_data = NULL;
        return data;
    }
}

void raop_buffer_handle_resends(raop_buffer_t *raop_buffer, raop_resend_cb_t resend_cb, void *opaque) {
    assert(raop_buffer);
    assert(resend_cb);

    if (seqnum_cmp(raop_buffer->first_seqnum, raop_buffer->last_seqnum) < 0) {
        unsigned short seqnum, count = 0;
        logger_log(raop_buffer->logger, LOGGER_DEBUG, "raop_buffer_handle_resends first_seqnum=%u last seqnum=%u",
                   raop_buffer->first_seqnum, raop_buffer->last_seqnum);
        for (seqnum = raop_buffer->first_seqnum; seqnum_cmp(seqnum, raop_buffer->last_seqnum) < 0; seqnum++) {
            raop_buffer_entry_t *entry = &raop_buffer->entries[seqnum % RAOP_BUFFER_LENGTH];
            if (entry->filled) {
                break;
            }
	    count++;
        }
        if (count){
            /* If the head of the buffer has been stuck on this same missing seqnum for many
             * rounds, the sender no longer has the packet (flushed on a track skip, or it only
             * answers with empty resend responses) -- skip the whole leading run of holes so
             * playback resumes from the next packet we actually have, instead of stalling
             * until the buffer window overruns. */
            if (raop_buffer->stall_count > 0 &&
                seqnum_cmp(raop_buffer->first_seqnum, raop_buffer->stalled_seqnum) == 0) {
                if (++raop_buffer->stall_count > RAOP_RESEND_STALL_LIMIT) {
                    logger_log(raop_buffer->logger, LOGGER_INFO,
                               "raop_buffer: giving up on %u unrecoverable audio packet(s), skipping seqnums %u-%u",
                               count, raop_buffer->first_seqnum,
                               (unsigned short) (raop_buffer->first_seqnum + count - 1));
                    raop_buffer->first_seqnum += count;
                    raop_buffer->stall_count = 0;
                    return;
                }
            } else {
                raop_buffer->stalled_seqnum = raop_buffer->first_seqnum;
                raop_buffer->stall_count = 1;
            }
            resend_cb(opaque, raop_buffer->first_seqnum, count);
        } else {
            raop_buffer->stall_count = 0;
        }
    }
}

void raop_buffer_flush(raop_buffer_t *raop_buffer, int next_seq) {
    assert(raop_buffer);

    for (int i = 0; i < RAOP_BUFFER_LENGTH; i++) {
        if (raop_buffer->entries[i].payload_data) {
            free(raop_buffer->entries[i].payload_data);
            raop_buffer->entries[i].payload_data = NULL;   
            raop_buffer->entries[i].payload_size = 0;
        }
        raop_buffer->entries[i].filled = 0;
    }
    if (next_seq < 0 || next_seq > 0xffff) {
        raop_buffer->is_empty = 1;
    } else {
        raop_buffer->first_seqnum = next_seq;
        raop_buffer->last_seqnum = next_seq - 1;
    }
    raop_buffer->stall_count = 0;
    raop_buffer->late_reject_count = 0;
}
