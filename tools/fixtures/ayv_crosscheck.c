/* Independent read-side check of the AYV1/AYV2 fixtures.
 *
 * Deliberately does not share code with freshgram_fixtures.py: it uses
 * OpenSSL AES_ige_encrypt (the same primitive TDesktop wraps) and zlib.
 *
 * build: cc -O2 -o ayv_crosscheck ayv_crosscheck.c -lcrypto -lz
 * use:   ayv_crosscheck ige-vector
 *        ayv_crosscheck open <auth-key-seed> <file> <ayv1|ayv2> <out.db>
 */

#include <openssl/aes.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static void die(const char *msg) {
    fprintf(stderr, "ayv_crosscheck: %s\n", msg);
    exit(2);
}

static unsigned char *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open input");
    if (fseek(f, 0, SEEK_END) != 0) die("seek failed");
    long end = ftell(f);
    if (end < 0) die("tell failed");
    rewind(f);
    unsigned char *data = malloc((size_t)end);
    if (!data) die("out of memory");
    if (fread(data, 1, (size_t)end, f) != (size_t)end) die("short read");
    fclose(f);
    *size = (size_t)end;
    return data;
}

static void write_file(const char *path, const unsigned char *data, size_t size) {
    FILE *f = fopen(path, "wb");
    if (!f) die("cannot open output");
    if (fwrite(data, 1, size, f) != size) die("short write");
    fclose(f);
}

static void auth_key_from_seed(const char *seed, unsigned char out[256]) {
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char *)seed, strlen(seed), digest);
    for (int i = 0; i < 8; ++i) memcpy(out + i * 32, digest, 32);
}

static void prepare_oldmtp(const unsigned char msg_key[16],
                           const unsigned char auth[256],
                           unsigned char aes_key[32], unsigned char aes_iv[32]) {
    const unsigned x = 8;

    unsigned char data_a[48], data_b[48], data_c[48], data_d[48];
    unsigned char sha_a[20], sha_b[20], sha_c[20], sha_d[20];

    memcpy(data_a, msg_key, 16);
    memcpy(data_a + 16, auth + x, 32);
    SHA1(data_a, sizeof(data_a), sha_a);

    memcpy(data_b, auth + 32 + x, 16);
    memcpy(data_b + 16, msg_key, 16);
    memcpy(data_b + 32, auth + 48 + x, 16);
    SHA1(data_b, sizeof(data_b), sha_b);

    memcpy(data_c, auth + 64 + x, 32);
    memcpy(data_c + 32, msg_key, 16);
    SHA1(data_c, sizeof(data_c), sha_c);

    memcpy(data_d, msg_key, 16);
    memcpy(data_d + 16, auth + 96 + x, 32);
    SHA1(data_d, sizeof(data_d), sha_d);

    memcpy(aes_key, sha_a, 8);
    memcpy(aes_key + 8, sha_b + 8, 12);
    memcpy(aes_key + 20, sha_c + 4, 12);
    memcpy(aes_iv, sha_a + 8, 12);
    memcpy(aes_iv + 12, sha_b, 8);
    memcpy(aes_iv + 20, sha_c + 16, 4);
    memcpy(aes_iv + 24, sha_d, 8);
}

static unsigned char *ayv1_open(const unsigned char *blob, size_t size,
                                const unsigned char auth[256], size_t *out_size) {
    if (size < 4 + 16 + 16 || memcmp(blob, "AYV1", 4) != 0)
        die("bad AYV1 header");
    const unsigned char *checksum = blob + 4;
    const unsigned char *cipher = blob + 20;
    size_t cipher_size = size - 20;
    if (cipher_size % 16) die("AYV1 ciphertext is not block aligned");

    unsigned char aes_key[32], aes_iv[32];
    prepare_oldmtp(checksum, auth, aes_key, aes_iv);

    AES_KEY key;
    if (AES_set_decrypt_key(aes_key, 256, &key) != 0) die("AES key setup failed");
    unsigned char *plain = malloc(cipher_size);
    if (!plain) die("out of memory");
    AES_ige_encrypt(cipher, plain, cipher_size, &key, aes_iv, AES_DECRYPT);

    unsigned char digest[20];
    SHA1(plain, cipher_size, digest);
    if (memcmp(digest, checksum, 16) != 0) die("AYV1 checksum mismatch");

    if (cipher_size < 8) die("AYV1 payload too small");
    unsigned original = (unsigned)plain[0] | ((unsigned)plain[1] << 8)
        | ((unsigned)plain[2] << 16) | ((unsigned)plain[3] << 24);
    if (original < 8 || original > cipher_size) die("bad AYV1 original size");
    unsigned length = ((unsigned)plain[4] << 24) | ((unsigned)plain[5] << 16)
        | ((unsigned)plain[6] << 8) | (unsigned)plain[7];
    if ((size_t)length + 8 > original) die("bad AYV1 QByteArray length");

    unsigned char *result = malloc(length ? length : 1);
    if (!result) die("out of memory");
    if (length) memcpy(result, plain + 8, length);
    free(plain);
    *out_size = length;
    return result;
}

static unsigned char *ayv2_open(const unsigned char *blob, size_t size,
                                const unsigned char auth[256], size_t *out_size) {
    if (size < 4 + 4 + 8 || memcmp(blob, "AYV2", 4) != 0)
        die("bad AYV2 header");
    size_t pos = 4;
    size_t capacity = 0, used = 0;
    unsigned char *plain = NULL;
    while (1) {
        if (pos + 4 > size) die("truncated AYV2 block length");
        unsigned block = ((unsigned)blob[pos] << 24) | ((unsigned)blob[pos + 1] << 16)
            | ((unsigned)blob[pos + 2] << 8) | (unsigned)blob[pos + 3];
        pos += 4;
        if (block == 0) break;
        if (pos + block > size) die("truncated AYV2 block");
        size_t packed_size = 0;
        unsigned char *packed = ayv1_open(blob + pos, block, auth, &packed_size);
        pos += block;
        if (packed_size < 4) die("AYV2 packed block too small");
        unsigned expected = ((unsigned)packed[0] << 24)
            | ((unsigned)packed[1] << 16) | ((unsigned)packed[2] << 8)
            | (unsigned)packed[3];
        if (used + expected > capacity) {
            capacity = (used + expected) * 2 + 4096;
            unsigned char *grown = realloc(plain, capacity);
            if (!grown) die("out of memory");
            plain = grown;
        }
        uLongf got = expected;
        if (uncompress(plain + used, &got, packed + 4, packed_size - 4) != Z_OK)
            die("AYV2 zlib inflate failed");
        if (got != expected) die("AYV2 inflated size mismatch");
        used += expected;
        free(packed);
    }
    if (pos + 8 != size) die("AYV2 trailing data");
    unsigned long long declared = 0;
    for (int i = 0; i < 8; ++i)
        declared = (declared << 8) | blob[pos + i];
    if (declared != used) die("AYV2 total size mismatch");
    *out_size = used;
    return plain;
}

static void print_hex(const unsigned char *data, size_t size) {
    for (size_t i = 0; i < size; ++i) printf("%02x", data[i]);
    printf("\n");
}

/* FGV1/FGV2: AES-256-GCM, key = SHA256(label || localKey),
 * layout magic(4) | nonce(12) | tag(16) | ciphertext, FGV2 binds context. */
static unsigned char *fgv_open(const unsigned char *blob, size_t size,
                               const unsigned char auth[256], const char *context,
                               size_t *out_size) {
    const int bound = memcmp(blob, "FGV2", 4) == 0;
    if (!bound && memcmp(blob, "FGV1", 4) != 0) die("bad FGV magic");
    if (size < 32) die("truncated FGV header");

    static const char label[] = "freshGram/secret-chats/vault/v1";
    unsigned char key[32];
    SHA256_CTX sha;
    SHA256_Init(&sha);
    SHA256_Update(&sha, label, sizeof(label) - 1);
    SHA256_Update(&sha, auth, 256);
    SHA256_Final(key, &sha);

    const unsigned char *nonce = blob + 4;
    const unsigned char *tag = blob + 16;
    const unsigned char *cipher = blob + 32;
    size_t cipher_size = size - 32;

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) die("EVP context allocation failed");
    unsigned char *plain = malloc(cipher_size ? cipher_size : 1);
    if (!plain) die("out of memory");
    int length = 0;
    int ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, NULL) == 1
        && EVP_DecryptInit_ex(ctx, NULL, NULL, key, nonce) == 1;
    if (ok && bound && context[0]) {
        ok = EVP_DecryptUpdate(ctx, NULL, &length,
                               (const unsigned char *)context,
                               (int)strlen(context)) == 1;
    }
    if (ok) {
        ok = EVP_DecryptUpdate(ctx, plain, &length, cipher,
                               (int)cipher_size) == 1;
    }
    int total = length;
    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16,
                                 (void *)tag) == 1;
    }
    if (ok) {
        ok = EVP_DecryptFinal_ex(ctx, plain + total, &length) == 1;
    }
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) die("FGV authentication failed");
    *out_size = cipher_size;
    return plain;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "ige-vector") == 0) {
        unsigned char key[32], iv[32], plain[48], cipher[48];
        for (int i = 0; i < 32; ++i) key[i] = (unsigned char)i;
        for (int i = 0; i < 32; ++i) iv[i] = (unsigned char)(0x20 + i);
        for (int i = 0; i < 48; ++i) plain[i] = (unsigned char)(0x40 + i);
        AES_KEY aes;
        if (AES_set_encrypt_key(key, 256, &aes) != 0) die("AES key setup failed");
        AES_ige_encrypt(plain, cipher, sizeof(plain), &aes, iv, AES_ENCRYPT);
        print_hex(cipher, sizeof(cipher));
        return 0;
    }

    if (argc == 6 && strcmp(argv[1], "fgv-open") == 0) {
        unsigned char auth[256];
        auth_key_from_seed(argv[2], auth);
        size_t size = 0;
        unsigned char *blob = read_file(argv[3], &size);
        size_t plain_size = 0;
        unsigned char *plain = fgv_open(blob, size, auth, argv[4], &plain_size);
        write_file(argv[5], plain, plain_size);
        printf("%zu\n", plain_size);
        free(plain);
        free(blob);
        return 0;
    }

    if (argc != 6 || strcmp(argv[1], "open") != 0) {
        fprintf(stderr, "usage: %s ige-vector | open <seed> <file> <ayv1|ayv2> <out.db>\n"
                        "       %s fgv-open <seed> <file> <context> <out>\n",
                argv[0], argv[0]);
        return 2;
    }

    unsigned char auth[256];
    auth_key_from_seed(argv[2], auth);
    size_t size = 0;
    unsigned char *blob = read_file(argv[3], &size);
    size_t plain_size = 0;
    unsigned char *plain = (strcmp(argv[4], "ayv1") == 0)
        ? ayv1_open(blob, size, auth, &plain_size)
        : ayv2_open(blob, size, auth, &plain_size);
    write_file(argv[5], plain, plain_size);
    printf("%zu\n", plain_size);
    free(plain);
    free(blob);
    return 0;
}
