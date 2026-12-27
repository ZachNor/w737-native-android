// SPDX-License-Identifier: Apache-2.0
// <linux/qrtr.h>, or the parts of it that we need where the headers do not have it
#pragma once

#include <sys/socket.h>

#include <cstdint>

#if defined(__has_include) && __has_include(<linux/qrtr.h>)
#include <linux/qrtr.h>
#else
#define QRTR_NODE_BCAST 0xffffffffu
#define QRTR_PORT_CTRL  0xfffffffeu
enum qrtr_pkt_type {
    QRTR_TYPE_DATA = 1,
    QRTR_TYPE_HELLO = 2,
    QRTR_TYPE_BYE = 3,
    QRTR_TYPE_NEW_SERVER = 4,
    QRTR_TYPE_DEL_SERVER = 5,
    QRTR_TYPE_DEL_CLIENT = 6,
    QRTR_TYPE_RESUME_TX = 7,
    QRTR_TYPE_EXIT = 8,
    QRTR_TYPE_PING = 9,
    QRTR_TYPE_NEW_LOOKUP = 10,
    QRTR_TYPE_DEL_LOOKUP = 11,
};
struct sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};
struct qrtr_ctrl_pkt {
    uint32_t cmd;
    union {
        struct {
            uint32_t service;
            uint32_t instance;
            uint32_t node;
            uint32_t port;
        } server;
        struct {
            uint32_t node;
            uint32_t port;
        } client;
    };
} __attribute__((packed));
#endif

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif
