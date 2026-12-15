/*
 * Horton Cam – protokoll v1 állandók (docs/PROTOKOLL.md)
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#define HC_MSG_HELLO 0x01
#define HC_MSG_CONFIG 0x02
#define HC_MSG_CONFIG_ACK 0x03
#define HC_MSG_VIDEO_CONFIG 0x10
#define HC_MSG_VIDEO_FRAME 0x11
#define HC_MSG_CONTROL 0x30
#define HC_MSG_STATUS 0x31
#define HC_MSG_PING 0x40
#define HC_MSG_PONG 0x41
#define HC_MSG_PAIR_PROOF 0x50
#define HC_MSG_PAIR_OK 0x51
#define HC_MSG_BYE 0x7F

#define HC_FLAG_KEYFRAME 0x01

#define HC_PROTOCOL_VERSION 1
#define HC_HEADER_SIZE 8
#define HC_MAX_VIDEO_PAYLOAD (8u * 1024u * 1024u)
#define HC_MAX_OTHER_PAYLOAD (64u * 1024u)
#define HC_MAX_CODEC_CONFIG (64u * 1024u)

#define HC_DEFAULT_PORT 47110
#define HC_PING_INTERVAL_NS (2000000000ULL)
#define HC_IDLE_TIMEOUT_NS (15000000000ULL)
#define HC_CONNECT_TIMEOUT_MS 3000

static inline unsigned int hc_max_payload(unsigned char type)
{
	return (type == HC_MSG_VIDEO_FRAME || type == HC_MSG_VIDEO_CONFIG) ? HC_MAX_VIDEO_PAYLOAD
									    : HC_MAX_OTHER_PAYLOAD;
}
