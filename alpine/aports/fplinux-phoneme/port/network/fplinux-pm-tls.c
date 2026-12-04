/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
#define _GNU_SOURCE

#include "network-internal.h"

#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/oid.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

struct fplinux_pm_tls {
	mbedtls_ssl_context session;
	mbedtls_x509_crt rejected;
	uint32_t verify_flags;
	bool established;
	int fd;
};

static mbedtls_ssl_config config;
static mbedtls_x509_crt authorities;
static mbedtls_ctr_drbg_context random_state;
static mbedtls_entropy_context entropy;
static bool loaded;

void fplinux_pm_tls_cleanup(void)
{
	mbedtls_ssl_config_free(&config);
	mbedtls_x509_crt_free(&authorities);
	mbedtls_ctr_drbg_free(&random_state);
	mbedtls_entropy_free(&entropy);
	loaded = false;
}

static bool load_configuration(void)
{
	if (loaded)
		return true;
	if (psa_crypto_init() != PSA_SUCCESS)
		return false;
	mbedtls_ssl_config_init(&config);
	mbedtls_x509_crt_init(&authorities);
	mbedtls_ctr_drbg_init(&random_state);
	mbedtls_entropy_init(&entropy);
	if (mbedtls_x509_crt_parse_file(
		    &authorities, "/etc/ssl/certs/ca-certificates.crt") < 0 ||
	    !authorities.raw.p ||
	    mbedtls_ctr_drbg_seed(&random_state, mbedtls_entropy_func, &entropy,
				  NULL, 0) != 0 ||
	    mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_CLIENT,
					MBEDTLS_SSL_TRANSPORT_STREAM,
					MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
		fplinux_pm_tls_cleanup();
		return false;
	}
	mbedtls_ssl_conf_min_tls_version(&config, MBEDTLS_SSL_VERSION_TLS1_2);
	mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
	mbedtls_ssl_conf_ca_chain(&config, &authorities, NULL);
	mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &random_state);
	loaded = true;
	return true;
}

static int verify_certificate(void *context, mbedtls_x509_crt *cert, int depth,
			      uint32_t *flags)
{
	struct fplinux_pm_tls *tls = context;

	(void)depth;
	if (*flags && !tls->rejected.raw.p) {
		tls->verify_flags = *flags;
		return mbedtls_x509_crt_parse_der(&tls->rejected, cert->raw.p,
						  cert->raw.len);
	}
	return 0;
}

static int send_encrypted(void *context, const unsigned char *data, size_t size)
{
	struct fplinux_pm_tls *tls = context;
	ssize_t count;

	do {
		count = send(tls->fd, data, size, MSG_NOSIGNAL);
	} while (count < 0 && errno == EINTR);
	if (count >= 0)
		return count;
	return errno == EAGAIN ? MBEDTLS_ERR_SSL_WANT_WRITE :
				 MBEDTLS_ERR_NET_SEND_FAILED;
}

static int receive_encrypted(void *context, unsigned char *data, size_t size)
{
	struct fplinux_pm_tls *tls = context;
	ssize_t count;

	do {
		count = recv(tls->fd, data, size, 0);
	} while (count < 0 && errno == EINTR);
	if (count >= 0)
		return count;
	return errno == EAGAIN ? MBEDTLS_ERR_SSL_WANT_READ :
				 MBEDTLS_ERR_NET_RECV_FAILED;
}

short fplinux_pm_tls_poll_events(int result)
{
	if (result == MBEDTLS_ERR_SSL_WANT_WRITE)
		return POLLOUT;
	if (result == MBEDTLS_ERR_SSL_WANT_READ)
		return POLLIN;
	return 0;
}

void fplinux_pm_tls_free(struct fplinux_pm_tls *tls, bool notify)
{
	if (!tls)
		return;
	if (notify && tls->established)
		mbedtls_ssl_close_notify(&tls->session);
	mbedtls_ssl_free(&tls->session);
	mbedtls_x509_crt_free(&tls->rejected);
	free(tls);
}

static bool start_tls(struct fplinux_pm_endpoint *endpoint, const char *host)
{
	struct fplinux_pm_tls *tls;

	if (!load_configuration())
		return false;
	tls = calloc(1, sizeof(*tls));
	if (!tls)
		return false;
	tls->fd = endpoint->fd;
	mbedtls_ssl_init(&tls->session);
	mbedtls_x509_crt_init(&tls->rejected);
	if (mbedtls_ssl_setup(&tls->session, &config) != 0 ||
	    mbedtls_ssl_set_hostname(&tls->session, host) != 0) {
		fplinux_pm_tls_free(tls, false);
		return false;
	}
	mbedtls_ssl_set_verify(&tls->session, verify_certificate, tls);
	mbedtls_ssl_set_bio(&tls->session, tls, send_encrypted,
			    receive_encrypted, NULL);
	endpoint->tls = tls;
	return true;
}

int fplinux_pm_tls_transfer(struct fplinux_pm_tls *tls, bool write,
			    unsigned char *buffer, int length)
{
	int result;

	if (write)
		return mbedtls_ssl_write(&tls->session, buffer, length);
	result = mbedtls_ssl_read(&tls->session, buffer, length);
	return result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ? 0 : result;
}

int fplinux_pm_tls_available(const struct fplinux_pm_tls *tls)
{
	return mbedtls_ssl_get_bytes_avail(&tls->session);
}

/* Values of javax.microedition.pki.CertificateException.getReason(). */
enum certificate_reason {
	CERT_EXPIRED = 3,
	CERT_NOT_YET_VALID = 6,
	CERT_NAME_MISMATCH = 7,
	CERT_UNRECOGNIZED_ISSUER = 8,
	CERT_INAPPROPRIATE_KEY_USAGE = 10,
	CERT_VERIFICATION_FAILED = 14,
};

static int certificate_reason(uint32_t flags)
{
	if (flags & MBEDTLS_X509_BADCERT_EXPIRED)
		return CERT_EXPIRED;
	if (flags & MBEDTLS_X509_BADCERT_FUTURE)
		return CERT_NOT_YET_VALID;
	if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH)
		return CERT_NAME_MISMATCH;
	if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED)
		return CERT_UNRECOGNIZED_ISSUER;
	if (flags & (MBEDTLS_X509_BADCERT_KEY_USAGE |
		     MBEDTLS_X509_BADCERT_EXT_KEY_USAGE))
		return CERT_INAPPROPRIATE_KEY_USAGE;
	return CERT_VERIFICATION_FAILED;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_socket_SecureSocket_handshake(void)
{
	int id = KNI_GetParameterAsInt(1);
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);
	int result;
	short events;

	if (!endpoint) {
		fplinux_pm_endpoint_error("TLS handshake", ECANCELED);
		KNI_ReturnInt(0);
	}
	if (!endpoint->tls) {
		char host[NI_MAXHOST];
		bool valid;

		KNI_StartHandles(1);
		KNI_DeclareHandle(name);
		KNI_GetParameterAsObject(2, name);
		valid = fplinux_pm_network_string(name, host, sizeof(host));
		KNI_EndHandles();
		if (!valid || !start_tls(endpoint, host)) {
			KNI_ThrowNew("java/io/IOException",
				     "TLS setup or system certificate store");
			KNI_ReturnInt(0);
		}
	}
	result = mbedtls_ssl_handshake(&endpoint->tls->session);
	events = fplinux_pm_tls_poll_events(result);
	if (events)
		fplinux_pm_endpoint_wait(id, NETWORK_READ_SIGNAL, events);
	else if (result == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED)
		KNI_ReturnInt(certificate_reason(endpoint->tls->verify_flags));
	else if (result != 0)
		KNI_ThrowNew("java/io/IOException", "TLS negotiation failed");
	else
		endpoint->tls->established = true;
	KNI_ReturnInt(0);
}

static const mbedtls_x509_crt *
peer_certificate(const struct fplinux_pm_tls *tls)
{
	if (tls->rejected.raw.p)
		return &tls->rejected;
	return mbedtls_ssl_get_peer_cert(&tls->session);
}

static const char *certificate_text(const mbedtls_x509_crt *cert, int field,
				    char *buffer, size_t size)
{
	const char *description;

	if (!cert)
		return NULL;
	switch (field) {
	case 0:
		return mbedtls_x509_dn_gets(buffer, size, &cert->subject) >= 0 ?
			       buffer :
			       "";
	case 1:
		return mbedtls_x509_dn_gets(buffer, size, &cert->issuer) >= 0 ?
			       buffer :
			       "";
	case 2:
		snprintf(buffer, size, "%d", cert->version);
		return buffer;
	case 3:
		return mbedtls_oid_get_sig_alg_desc(&cert->sig_oid,
						    &description) == 0 ?
			       description :
			       "";
	case 4:
		return mbedtls_x509_serial_gets(buffer, size, &cert->serial) >=
				       0 ?
			       buffer :
			       "";
	default:
		return NULL;
	}
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_com_sun_midp_io_j2me_socket_SecureSocket_getText(void)
{
	struct fplinux_pm_endpoint *endpoint =
		fplinux_pm_endpoint_get(KNI_GetParameterAsInt(1));
	int field = KNI_GetParameterAsInt(2);
	char buffer[1024];
	const char *text = NULL;

	KNI_StartHandles(1);
	KNI_DeclareHandle(result);
	if (endpoint && endpoint->tls) {
		struct fplinux_pm_tls *tls = endpoint->tls;

		if (field == 5) {
			text = mbedtls_ssl_get_version_number(&tls->session) ==
					       MBEDTLS_SSL_VERSION_TLS1_3 ?
				       "3.4" :
				       "3.3";
		} else if (field == 6) {
			text = mbedtls_ssl_get_ciphersuite(&tls->session);
		} else {
			text = certificate_text(peer_certificate(tls), field,
						buffer, sizeof(buffer));
		}
	}
	if (text)
		KNI_NewStringUTF(text, result);
	KNI_EndHandlesAndReturnObject(result);
}

KNIEXPORT KNI_RETURNTYPE_LONG
Java_com_sun_midp_io_j2me_socket_SecureSocket_getDate(void)
{
	struct fplinux_pm_endpoint *endpoint =
		fplinux_pm_endpoint_get(KNI_GetParameterAsInt(1));
	bool not_after = KNI_GetParameterAsBoolean(2);
	const mbedtls_x509_crt *cert = endpoint && endpoint->tls ?
					       peer_certificate(endpoint->tls) :
					       NULL;
	const mbedtls_x509_time *time;
	struct tm date = { 0 };

	if (!cert)
		KNI_ReturnLong(0);
	time = not_after ? &cert->valid_to : &cert->valid_from;
	date.tm_year = time->year - 1900;
	date.tm_mon = time->mon - 1;
	date.tm_mday = time->day;
	date.tm_hour = time->hour;
	date.tm_min = time->min;
	date.tm_sec = time->sec;
	KNI_ReturnLong((jlong)timegm(&date) * 1000);
}
