/* SPDX-License-Identifier: MIT */
/* fplinux-check: package-embedded */

#include "includes.h"
#include "atomicio.h"
#include "crypto_desc.h"
#include "dbrandom.h"
#include "dbutil.h"
#include "fplinux-wifi-ssh.h"
#include "fplinux-wifi-ssh-wire.h"
#include "runopts.h"
#include "signkey.h"
#include "gensignkey.h"

#include <ifaddrs.h>
#include <net/if.h>
#include <sys/file.h>
#include <sys/prctl.h>

#define HOST_KEY "host-key"
#define AUTHORIZED_KEYS "authorized_keys"
#define HOST_KEY_PATH FPLINUX_WIFI_SSH_DIRECTORY "/" HOST_KEY
#define KEY_INPUT_BYTES 4096

struct wifi_ssh_credentials {
	int has_password;
	int has_key;
};

struct wifi_ssh_state {
	int enabled;
	enum fplinux_wifi_ssh_auth auth;
	int allow_root;
	struct wifi_ssh_credentials user;
	struct wifi_ssh_credentials root;
	char *fingerprint;
};

static const char *const auth_names[] = {
	[FPLINUX_WIFI_SSH_AUTH_PASSWORD] = "password",
	[FPLINUX_WIFI_SSH_AUTH_KEY] = "key",
	[FPLINUX_WIFI_SSH_AUTH_EITHER] = "either",
};

enum fplinux_wifi_ssh_auth fplinux_wifi_ssh_parse_auth(const char *name)
{
	for (size_t i = 1; i < ARRAY_SIZE(auth_names); i++) {
		if (!strcmp(name, auth_names[i]))
			return i;
	}
	return FPLINUX_WIFI_SSH_AUTH_INVALID;
}

int fplinux_wifi_ssh_accepts_account(const char *name, uid_t uid)
{
	return uid == 0 ? !strcmp(name, FPLINUX_WIFI_SSH_ADMIN) :
			  !strcmp(name, FPLINUX_WIFI_SSH_USER);
}

static int open_store(int create)
{
	struct stat info;
	int directory;

	if (create && mkdir(FPLINUX_WIFI_SSH_DIRECTORY, 0700) < 0 &&
	    errno != EEXIST)
		dropbear_exit("Cannot create Wi-Fi SSH state: %s",
			      strerror(errno));
	directory = open(FPLINUX_WIFI_SSH_DIRECTORY,
			 O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (directory < 0 && !create && errno == ENOENT)
		return -1;
	if (directory < 0 || fstat(directory, &info) < 0 ||
	    flock(directory, LOCK_EX) < 0)
		dropbear_exit("Cannot open Wi-Fi SSH state: %s",
			      strerror(errno));
	if (info.st_uid != 0 || (info.st_mode & 077) != 0)
		dropbear_exit("Wi-Fi SSH state must be private to root");
	return directory;
}

static int file_exists(int directory, const char *name)
{
	struct stat info;

	if (fstatat(directory, name, &info, AT_SYMLINK_NOFOLLOW) < 0) {
		if (errno == ENOENT)
			return 0;
		dropbear_exit("Cannot inspect Wi-Fi SSH %s: %s", name,
			      strerror(errno));
	}
	if (!S_ISREG(info.st_mode) || info.st_uid != 0 ||
	    (info.st_mode & 077) != 0 || info.st_size == 0)
		dropbear_exit("Invalid Wi-Fi SSH %s file", name);
	return 1;
}

/* A short read terminates at EOF, including for a pipe from Session. */
static ssize_t read_text(int fd, char *text, size_t capacity)
{
	size_t length = 0;

	while (length < capacity) {
		ssize_t received = read(fd, text + length, capacity - length);

		if (received == 0) {
			if (memchr(text, '\0', length))
				return -1;
			text[length] = '\0';
			return length;
		}
		if (received < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		length += received;
	}
	return -1;
}

static void publish_file(int directory, const char *name, void *data,
			 size_t length)
{
	char temporary[64];
	const char *temporary_name;
	int error = 0;
	int fd;

	snprintf(temporary, sizeof(temporary),
		 "/proc/self/fd/%d/.pending-XXXXXX", directory);
	temporary_name = strrchr(temporary, '/') + 1;
	fd = mkostemp(temporary, O_CLOEXEC);

	if (fd < 0)
		dropbear_exit("Cannot create Wi-Fi SSH %s: %s", name,
			      strerror(errno));
	if (atomicio(vwrite, fd, data, length) != length || fsync(fd) < 0)
		error = errno ? errno : EIO;
	if (close(fd) < 0 && !error)
		error = errno;
	if (!error && renameat(directory, temporary_name, directory, name) < 0)
		error = errno;
	if (error) {
		unlinkat(directory, temporary_name, 0);
		dropbear_exit("Cannot save Wi-Fi SSH %s: %s", name,
			      strerror(error));
	}
	if (fsync(directory) < 0)
		dropbear_log(LOG_WARNING, "Cannot sync Wi-Fi SSH %s: %s", name,
			     strerror(errno));
}

static char *host_fingerprint(void)
{
	enum signkey_type type = DROPBEAR_SIGNKEY_ED25519;
	sign_key *key = new_sign_key();
	buffer *public_key = buf_new(MAX_PUBKEY_SIZE);
	char *fingerprint;

	if (readhostkey(HOST_KEY_PATH, key, &type) != DROPBEAR_SUCCESS ||
	    type != DROPBEAR_SIGNKEY_ED25519)
		dropbear_exit("Invalid Wi-Fi SSH host key");
	buf_put_pub_key(public_key, key, type);
	buf_setpos(public_key, 4);
	fingerprint = sign_key_fingerprint(
		buf_getptr(public_key, public_key->len - public_key->pos),
		public_key->len - public_key->pos);
	buf_free(public_key);
	sign_key_free(key);
	return fingerprint;
}

static struct passwd *lookup_account(const char *name)
{
	struct passwd *account = getpwnam(name);

	if (!account ||
	    !fplinux_wifi_ssh_accepts_account(name, account->pw_uid))
		return NULL;
	return account;
}

static struct wifi_ssh_credentials account_credentials(const char *name)
{
	struct wifi_ssh_credentials credentials = { 0 };
	const struct passwd *account = lookup_account(name);
	struct stat info;
	const char *hash;
	char *key_path;
	size_t path_bytes;

	if (!account)
		return credentials;
	path_bytes = strlen(account->pw_dir) + sizeof("/.ssh/" AUTHORIZED_KEYS);
	key_path = m_malloc(path_bytes);
	snprintf(key_path, path_bytes, "%s/.ssh/" AUTHORIZED_KEYS,
		 account->pw_dir);
	credentials.has_key = stat(key_path, &info) == 0 &&
			      S_ISREG(info.st_mode) && info.st_size > 0;
	m_free(key_path);

	hash = account->pw_passwd;
	if (hash && !strcmp(hash, "x")) {
		const struct spwd *shadow = getspnam(name);

		hash = shadow ? shadow->sp_pwdp : NULL;
	}
	credentials.has_password = hash && *hash && *hash != '!' &&
				   *hash != '*';
	return credentials;
}

static void load_policy(int directory, struct wifi_ssh_state *state)
{
	uint8_t data[FPLINUX_WIFI_SSH_RECORD_BYTES];
	struct fplinux_wifi_ssh_policy policy;
	struct stat info;
	size_t length = 0;
	int fd;

	fd = openat(directory, "policy",
		    O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0 && errno == ENOENT)
		return;
	if (fd < 0)
		dropbear_exit("Cannot open Wi-Fi SSH policy: %s",
			      strerror(errno));
	if (fstat(fd, &info) < 0)
		dropbear_exit("Cannot inspect Wi-Fi SSH policy: %s",
			      strerror(errno));
	if (!S_ISREG(info.st_mode) || info.st_uid != 0 ||
	    (info.st_mode & 077) != 0 || info.st_size == 0)
		dropbear_exit("Invalid Wi-Fi SSH policy file");
	for (;;) {
		ssize_t count = read(fd, data + length, sizeof(data) - length);

		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0)
			dropbear_exit("Cannot read Wi-Fi SSH policy: %s",
				      strerror(errno));
		if (!count)
			break;
		length += count;
		if (length == sizeof(data))
			dropbear_exit("Invalid Wi-Fi SSH policy");
	}
	close(fd);
	if (!fplinux_wifi_ssh_policy_decode(data, length, &policy))
		dropbear_exit("Invalid Wi-Fi SSH policy");
	state->enabled = policy.enabled;
	state->auth = policy.auth;
	state->allow_root = policy.allow_root;
}

static void save_policy(int directory, const struct wifi_ssh_state *state)
{
	struct fplinux_wifi_ssh_policy policy = {
		.enabled = state->enabled,
		.auth = state->auth,
		.allow_root = state->allow_root,
	};
	uint8_t data[FPLINUX_WIFI_SSH_RECORD_BYTES];
	size_t length;

	if (!fplinux_wifi_ssh_policy_encode(&policy, data, sizeof(data),
					    &length))
		dropbear_exit("Cannot encode Wi-Fi SSH policy");
	publish_file(directory, "policy", data, length);
}

static void load_state(int directory, struct wifi_ssh_state *state)
{
	state->user = account_credentials(FPLINUX_WIFI_SSH_USER);
	state->root = account_credentials(FPLINUX_WIFI_SSH_ADMIN);
	if (directory < 0)
		return;
	load_policy(directory, state);
	if (file_exists(directory, HOST_KEY))
		state->fingerprint = host_fingerprint();
}

static void wait_for_credential_update(pid_t child, const char *credential)
{
	int status;
	pid_t result;

	do {
		result = waitpid(child, &status, 0);
	} while (result < 0 && errno == EINTR);
	if (result < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
		dropbear_exit("Cannot update Wi-Fi SSH %s", credential);
}

static void save_password(const struct passwd *account)
{
	char password[DROPBEAR_MAX_PASSWORD_LEN + 1];
	char record[sizeof(FPLINUX_WIFI_SSH_USER) + sizeof(password) + 1];
	int input[2];
	pid_t child;
	size_t record_bytes;
	size_t written;

	if (read_text(STDIN_FILENO, password, sizeof(password)) <= 0 ||
	    strpbrk(password, "\r\n")) {
		m_burn(password, sizeof(password));
		dropbear_exit("Invalid account password length or encoding");
	}
	record_bytes = snprintf(record, sizeof(record), "%s:%s\n",
				account->pw_name, password);
	m_burn(password, sizeof(password));

	if (pipe2(input, O_CLOEXEC) < 0) {
		m_burn(record, sizeof(record));
		dropbear_exit("Cannot open chpasswd input: %s",
			      strerror(errno));
	}
	/* The one short record fits in the pipe before chpasswd starts. */
	written = atomicio(vwrite, input[1], record, record_bytes);
	m_burn(record, sizeof(record));
	close(input[1]);
	if (written != record_bytes)
		dropbear_exit("Cannot write chpasswd input");
	child = fork();
	if (child < 0)
		dropbear_exit("Cannot start chpasswd: %s", strerror(errno));
	if (child == 0) {
		if (dup2(input[0], STDIN_FILENO) < 0)
			dropbear_exit("Cannot redirect chpasswd input: %s",
				      strerror(errno));
		close(input[0]);
		execl("/bin/busybox", "busybox", "chpasswd", (char *)NULL);
		dropbear_exit("Cannot start chpasswd: %s", strerror(errno));
	}
	close(input[0]);
	wait_for_credential_update(child, "password");
}

static void publish_key(const struct passwd *account, char *record,
			size_t length)
{
	int directory;

	/* Resolve and update the home directory with the account's permissions. */
	if (setgroups(0, NULL) < 0 || setgid(account->pw_gid) < 0 ||
	    setuid(account->pw_uid) < 0)
		dropbear_exit("Cannot use Wi-Fi SSH account permissions: %s",
			      strerror(errno));
	if (chdir(account->pw_dir) < 0 ||
	    (mkdir(".ssh", 0700) < 0 && errno != EEXIST))
		dropbear_exit("Cannot create account .ssh directory: %s",
			      strerror(errno));
	directory = open(".ssh", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (directory < 0)
		dropbear_exit("Cannot open account .ssh directory: %s",
			      strerror(errno));
	publish_file(directory, AUTHORIZED_KEYS, record, length);
	close(directory);
}

static void save_key(const struct passwd *account)
{
	static const unsigned char key_header[] = "\x00\x00\x00\x0b"
						  "ssh-ed25519"
						  "\x00\x00\x00\x20";
	static const char algorithm[] = "ssh-ed25519";
	const char *const whitespace = " \t";
	char input[KEY_INPUT_BYTES + 1];
	char record[sizeof(algorithm) + 68 + 2];
	unsigned char key[51];
	unsigned long key_bytes = sizeof(key);
	ssize_t length;
	char *encoded;
	size_t encoded_bytes;
	pid_t child;

	length = read_text(STDIN_FILENO, input, sizeof(input));
	if (length > 0 && input[length - 1] == '\n')
		input[--length] = '\0';
	if (length > 0 && input[length - 1] == '\r')
		input[--length] = '\0';
	if (length <= 0 || strpbrk(input, "\r\n") ||
	    strncmp(input, algorithm, sizeof(algorithm) - 1) ||
	    !input[sizeof(algorithm) - 1] ||
	    !strchr(whitespace, input[sizeof(algorithm) - 1]))
		dropbear_exit("Expected one OpenSSH ssh-ed25519 public key");
	encoded = input + sizeof(algorithm) - 1;
	encoded += strspn(encoded, whitespace);
	encoded_bytes = strcspn(encoded, whitespace);
	if (encoded_bytes != 68 ||
	    base64_strict_decode((const unsigned char *)encoded, encoded_bytes,
				 key, &key_bytes) != CRYPT_OK ||
	    key_bytes != sizeof(key) ||
	    memcmp(key, key_header, sizeof(key_header) - 1))
		dropbear_exit("Invalid Wi-Fi SSH Ed25519 public key");
	length = snprintf(record, sizeof(record), "%s %.*s\n", algorithm,
			  (int)encoded_bytes, encoded);
	child = fork();
	if (child < 0)
		dropbear_exit("Cannot start authorized_keys update: %s",
			      strerror(errno));
	if (child == 0) {
		publish_key(account, record, length);
		_exit(EXIT_SUCCESS);
	}
	wait_for_credential_update(child, "public key");
}

static int address_is_on_interface(const char *interface,
				   const struct in_addr *address)
{
	struct ifaddrs *interfaces;
	int found = 0;

	if (getifaddrs(&interfaces) < 0)
		dropbear_exit("Cannot inspect Wi-Fi interface: %s",
			      strerror(errno));
	for (const struct ifaddrs *entry = interfaces; entry;
	     entry = entry->ifa_next) {
		const struct sockaddr_in *ipv4 = (const void *)entry->ifa_addr;

		if (ipv4 && ipv4->sin_family == AF_INET &&
		    !strcmp(entry->ifa_name, interface) &&
		    (entry->ifa_flags & IFF_UP) &&
		    ipv4->sin_addr.s_addr == address->s_addr) {
			found = 1;
			break;
		}
	}
	freeifaddrs(interfaces);
	return found;
}

static int
has_usable_credentials(enum fplinux_wifi_ssh_auth auth,
		       const struct wifi_ssh_credentials *credentials)
{
	return (auth != FPLINUX_WIFI_SSH_AUTH_KEY &&
		credentials->has_password) ||
	       (auth != FPLINUX_WIFI_SSH_AUTH_PASSWORD && credentials->has_key);
}

static void serve(int directory, const struct wifi_ssh_state *state,
		  const char *interface, const char *address)
{
	char endpoint[INET_ADDRSTRLEN + sizeof(":22")];
	struct in_addr ipv4;
	const char *root_option = state->allow_root ? NULL : "-w";
	int usable = has_usable_credentials(state->auth, &state->user) ||
		     (state->allow_root &&
		      has_usable_credentials(state->auth, &state->root));

	if (!state->enabled || !state->fingerprint || !usable)
		dropbear_exit(
			"Wi-Fi SSH is disabled or has no usable credentials");
	if (!interface[0] || !strcmp(interface, "usb0") ||
	    inet_pton(AF_INET, address, &ipv4) != 1 ||
	    !address_is_on_interface(interface, &ipv4))
		dropbear_exit(
			"Wi-Fi SSH IPv4 address is not on the selected interface");
	snprintf(endpoint, sizeof(endpoint), "%s:22", address);
	close(directory);
	execl("/proc/self/exe", "/proc/self/exe", "dropbear", "-F", "-E", "-r",
	      HOST_KEY_PATH, "-Y", auth_names[state->auth], "-l", interface,
	      "-p", endpoint, root_option, (char *)NULL);
	dropbear_exit("Cannot start Wi-Fi SSH listener: %s", strerror(errno));
}

int fplinux_wifi_ssh_main(int argc, char **argv)
{
	struct wifi_ssh_state state = {
		.auth = FPLINUX_WIFI_SSH_AUTH_PASSWORD,
	};
	const char *command = argc > 1 ? argv[1] : "";
	const char *value = argc == 3 ? argv[2] : "";
	int switch_value = !strcmp(value, "0") || !strcmp(value, "1");
	int root_account = !strcmp(value, FPLINUX_WIFI_SSH_ADMIN);
	int known_account = root_account ||
			    !strcmp(value, FPLINUX_WIFI_SSH_USER);
	int change_enabled = argc == 3 && !strcmp(command, "enabled") &&
			     switch_value;
	int change_root = argc == 3 && !strcmp(command, "root") && switch_value;
	enum fplinux_wifi_ssh_auth auth = FPLINUX_WIFI_SSH_AUTH_INVALID;
	int change_password = argc == 3 && !strcmp(command, "password") &&
			      known_account;
	int change_key = argc == 3 && !strcmp(command, "key") && known_account;
	int show_state = argc == 2 && !strcmp(command, "state");
	int start_listener = argc == 4 && !strcmp(command, "serve");
	int directory;

	if (argc == 3 && !strcmp(command, "auth"))
		auth = fplinux_wifi_ssh_parse_auth(argv[2]);
	if (!change_enabled && !auth && !change_root && !change_password &&
	    !change_key && !show_state && !start_listener) {
		fprintf(stderr,
			"Usage: wifi-ssh state | enabled 0|1 | auth password|key|either | root 0|1\n"
			"       wifi-ssh password|key fplinux|root | serve INTERFACE IPV4\n");
		return 2;
	}
	if (geteuid() != 0)
		dropbear_exit("Wi-Fi SSH configuration requires root");
	if (start_listener) {
		pid_t parent = getppid();

		if (parent == 1 || prctl(PR_SET_PDEATHSIG, SIGKILL) < 0 ||
		    getppid() != parent)
			dropbear_exit("Wi-Fi SSH controller exited");
	}

	disallow_core();
	umask(077);
	crypto_init();
	directory = open_store(!show_state && !start_listener);
	load_state(directory, &state);
	if (start_listener)
		serve(directory, &state, argv[2], argv[3]);
	if (change_enabled) {
		state.enabled = value[0] == '1';
		if (state.enabled && !state.fingerprint) {
			if (signkey_generate(DROPBEAR_SIGNKEY_ED25519, 0,
					     HOST_KEY_PATH,
					     0) != DROPBEAR_SUCCESS)
				dropbear_exit(
					"Cannot create Wi-Fi SSH host key");
			state.fingerprint = host_fingerprint();
		}
		save_policy(directory, &state);
	} else if (auth) {
		state.auth = auth;
		save_policy(directory, &state);
	} else if (change_root) {
		state.allow_root = value[0] == '1';
		save_policy(directory, &state);
	} else if (change_password || change_key) {
		struct passwd *account = lookup_account(value);
		struct wifi_ssh_credentials *credentials =
			root_account ? &state.root : &state.user;

		if (!account)
			dropbear_exit("Wi-Fi SSH account '%s' is unavailable",
				      value);
		if (change_password)
			save_password(account);
		else
			save_key(account);
		*credentials = account_credentials(value);
	}
	if (directory >= 0)
		close(directory);
	{
		struct fplinux_wifi_ssh_snapshot snapshot = {
			.policy = { state.enabled, state.auth,
				    state.allow_root },
			.has_password = state.user.has_password,
			.has_key = state.user.has_key,
			.root_has_password = state.root.has_password,
			.root_has_key = state.root.has_key,
		};
		uint8_t data[FPLINUX_WIFI_SSH_RECORD_BYTES];
		size_t length;

		if (state.fingerprint) {
			if (strlen(state.fingerprint) >=
			    sizeof(snapshot.fingerprint))
				dropbear_exit("Invalid Wi-Fi SSH fingerprint");
			strcpy(snapshot.fingerprint, state.fingerprint);
		}
		if (!fplinux_wifi_ssh_snapshot_encode(&snapshot, data,
						      sizeof(data), &length) ||
		    atomicio(vwrite, STDOUT_FILENO, data, length) != length)
			dropbear_exit("Cannot write Wi-Fi SSH state");
	}
	m_free(state.fingerprint);
	return EXIT_SUCCESS;
}
