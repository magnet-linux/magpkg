#include "internal.h"
#include "md5.h"
#include "sha1.h"
#include "sha256.h"
#include "sha3.h"
#include "sha512.h"

Value *jn_digest(Context *c, const char *name, Str s)
{
    unsigned char digest[64];
    const unsigned char *bytes = (const unsigned char *)s.data;
    size_t n;
    if (!strcmp(name, "md5")) {
        md5_ctx ctx;
        rhash_md5_init(&ctx);
        rhash_md5_update(&ctx, bytes, s.size);
        rhash_md5_final(&ctx, digest);
        n = 16;
    } else if (!strcmp(name, "sha1")) {
        sha1_ctx ctx;
        rhash_sha1_init(&ctx);
        rhash_sha1_update(&ctx, bytes, s.size);
        rhash_sha1_final(&ctx, digest);
        n = 20;
    } else if (!strcmp(name, "sha256")) {
        sha256_ctx ctx;
        rhash_sha256_init(&ctx);
        rhash_sha256_update(&ctx, bytes, s.size);
        rhash_sha256_final(&ctx, digest);
        n = 32;
    } else if (!strcmp(name, "sha512")) {
        sha512_ctx ctx;
        rhash_sha512_init(&ctx);
        rhash_sha512_update(&ctx, bytes, s.size);
        rhash_sha512_final(&ctx, digest);
        n = 64;
    } else {
        sha3_ctx ctx;
        rhash_sha3_512_init(&ctx);
        rhash_sha3_update(&ctx, bytes, s.size);
        rhash_sha3_final(&ctx, digest);
        n = 64;
    }
    static const char digits[] = "0123456789abcdef";
    char *hex = jn_reserve(&c->mem, 2 * n + 1, 1);
    for (size_t i = 0; i < n; i++) {
        hex[2 * i] = digits[digest[i] >> 4];
        hex[2 * i + 1] = digits[digest[i] & 15];
    }
    return jn_string_value(c, (Str){hex, 2 * n});
}
