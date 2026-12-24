// Generate, verify and revoke API credentials independently of listener configuration.
#include "keys.h"
#include "../util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/rand.h>
#include <openssl/sha.h>
#endif

// Only the public suffix and a digest persist. An empty managed list still
// requires authentication, so revoking the last key cannot open the API.
enum { MAX_KEYS = 128, ID_LEN = 12 };
typedef struct { char id[ID_LEN + 1], name[97], digest[65]; } api_key;
static api_key keys[MAX_KEYS];
static int nkeys;
static bool managed;

static void hex32(char out[65], const unsigned char bytes[32]) {
    const char *hex = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out[2*i] = hex[bytes[i] >> 4];
        out[2*i+1] = hex[bytes[i] & 15];
    }
    out[64] = 0;
}

static bool generate(char secret[72]) {
    unsigned char bytes[32];
#ifdef _WIN32
    if (BCryptGenRandom(NULL, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return false;
#else
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) return false;
#endif
    memcpy(secret, "sk-ast-", 7);
    hex32(secret + 7, bytes);
    return true;
}

static bool hash_key(const char *key, char digest[65]) {
    unsigned char bytes[32];
#ifdef _WIN32
    BCRYPT_ALG_HANDLE alg;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) return false;
    NTSTATUS status = BCryptHash(alg, NULL, 0, (PUCHAR)key, (ULONG)strlen(key), bytes, sizeof(bytes));
    BCryptCloseAlgorithmProvider(alg, 0);
    if (status != 0) return false;
#else
    if (!SHA256((const unsigned char *)key, strlen(key), bytes)) return false;
#endif
    hex32(digest, bytes);
    return true;
}

static bool equal_key(const char *a, const char *b) {
    size_t n = strlen(a);
    if (n != strlen(b)) return false;
    unsigned diff = 0;
    for (size_t i = 0; i < n; ++i) diff |= (unsigned char)(a[i] ^ b[i]);
    return !diff;
}

bool api_keys_match(const char *value, const char *cli_key) {
    if (!value) return false;
    if (cli_key && *cli_key && equal_key(value, cli_key)) return true;
    char digest[65];
    if (!nkeys || strlen(value) != 71 || !hash_key(value, digest)) return false;
    for (int i = 0; i < nkeys; ++i)
        if (equal_key(digest, keys[i].digest)) return true;
    return false;
}

static int key_index(const char *id) {
    for (int i = 0; i < nkeys; ++i) if (!strcmp(keys[i].id, id)) return i;
    return -1;
}

bool api_keys_load(const jval *list) {
    if (!list) return true;  // settings saved before the first key
    managed = true;
    if (list->type != JARR || list->len > MAX_KEYS) return false;
    for (const jval *v = list->child; v; v = v->next) {
        const char *id = json_str(json_get(v, "id"), "");
        const char *digest = json_str(json_get(v, "digest"), "");
        const char *name = json_str(json_get(v, "name"), "");
        if (strlen(id) != ID_LEN || key_index(id) >= 0 || strlen(digest) != 64 ||
            strspn(digest, "0123456789abcdef") != 64 || strlen(name) >= sizeof(keys[0].name)) return false;
        api_key *k = &keys[nkeys++];
        strcpy(k->id, id);
        strcpy(k->name, name);
        strcpy(k->digest, digest);
    }
    return true;
}

void api_keys_write(jw *w, bool disk) {
    jw_key(w, "keys");
    jw_arr(w);
    for (int i = 0; i < nkeys; ++i) {
        jw_obj(w);
        jw_kstr(w, "id", keys[i].id);
        jw_kstr(w, "name", keys[i].name);
        if (disk) jw_kstr(w, "digest", keys[i].digest);
        jw_obj_end(w);
    }
    jw_arr_end(w);
}

const char *api_keys_change(const jval *create, const jval *revoke, char secret[72], bool (*save)(void)) {
    if (create) {
        if (revoke || create->type != JSTR || create->len >= sizeof(keys[0].name) || strlen(create->str) != create->len)
            return "Use a short name for the key.";
        if (nkeys == MAX_KEYS) return "Revoke a key before generating another.";
        api_key *k = &keys[nkeys];
        if (!generate(secret) || !hash_key(secret, k->digest)) return "Cannot generate a secure key.";
        strcpy(k->id, secret + strlen(secret) - ID_LEN);
        if (key_index(k->id) >= 0) return "Generate the key again.";
        strcpy(k->name, create->str);
        bool previous = managed;
        managed = true;
        nkeys++;
        if (save()) return NULL;
        nkeys--;
        managed = previous;
    } else {
        int i = key_index(json_str(revoke, ""));
        if (i < 0) return "No such API key.";
        api_key removed = keys[i];
        keys[i] = keys[--nkeys];
        if (save()) return NULL;
        keys[i] = removed;
        nkeys++;
    }
    return "Cannot save API keys.";
}

bool api_keys_managed(void) { return managed; }

void api_keys_lock_out(void) {
    managed = true;
    nkeys = 0;
}
