/* SPDX-License-Identifier: 0BSD */
#ifndef FPLINUX_MRE_SOCKET_TLS_H
#define FPLINUX_MRE_SOCKET_TLS_H

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct mbedtls_x509_crt;
struct mre_socket_tls;

struct mre_socket_tls *mre_socket_tls_create(const char *host, int auth);
void mre_socket_tls_destroy(struct mre_socket_tls *tls);
int mre_socket_tls_load_ca(struct mre_socket_tls *tls, const uint8_t *data,
			   size_t length);
int mre_socket_tls_start(struct mre_socket_tls *tls, int fd,
			 struct mbedtls_x509_crt *system_ca);
int mre_socket_tls_handshake(struct mre_socket_tls *tls);
int mre_socket_tls_verify(const struct mre_socket_tls *tls);
short mre_socket_tls_events(const struct mre_socket_tls *tls, short events);
int mre_socket_tls_read(struct mre_socket_tls *tls, uint8_t *data,
			size_t length);
int mre_socket_tls_write(struct mre_socket_tls *tls, const uint8_t *data,
			 size_t length);
int mre_socket_tls_flush(struct mre_socket_tls *tls, short events);
bool mre_socket_tls_has_pending(const struct mre_socket_tls *tls);
short mre_socket_tls_ready(struct mre_socket_tls *tls, short requested,
			   short events);
int mre_socket_tls_shutdown(struct mre_socket_tls *tls);

#endif
