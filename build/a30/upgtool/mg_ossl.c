#include "mg.h"
#include <stdlib.h>
#include <string.h>
#include <openssl/des.h>
#include <openssl/aes.h>
#include <openssl/md5.h>

void MD5_CalculateDigest(void *digest, const void *input, size_t length)
{
    MD5(input, length, digest);
}

void *md5_start()
{
    MD5_CTX *c = malloc(sizeof(MD5_CTX));
    MD5_Init(c);
    return c;
}

void md5_update(void *md5_obj, const void *input, size_t length)
{
    MD5_Update(md5_obj, input, length);
}

void md5_final(void *md5_obj, void *digest)
{
    MD5_Final(digest, md5_obj);
    free(md5_obj);
}

static void des_run(DES_key_schedule *ks, void *in, int size, void *out, int enc)
{
    if (size % 8)
        abort();
    for (int i = 0; i < size; i += 8)
        DES_ecb_encrypt((const_DES_cblock *)((uint8_t *)in + i), (DES_cblock *)((uint8_t *)out + i), ks, enc);
}

void mg_decrypt_fw(void *in, int size, void *out, uint8_t key[8])
{
    DES_key_schedule ks;
    DES_set_key_unchecked((const_DES_cblock *)key, &ks);
    des_run(&ks, in, size, out, DES_DECRYPT);
}

static DES_key_schedule g_des_dec, g_des_enc;

void des_ecb_dec_set_key(const uint8_t key[8])
{
    DES_set_key_unchecked((const_DES_cblock *)key, &g_des_dec);
}

void des_ecb_dec(void *in, int size, void *out)
{
    des_run(&g_des_dec, in, size, out, DES_DECRYPT);
}

void des_ecb_enc_set_key(const uint8_t key[8])
{
    DES_set_key_unchecked((const_DES_cblock *)key, &g_des_enc);
}

void des_ecb_enc(void *in, int size, void *out)
{
    des_run(&g_des_enc, in, size, out, DES_ENCRYPT);
}

static AES_KEY g_aes_ecb_dec, g_aes_ecb_enc, g_aes_cbc_dec, g_aes_cbc_enc;
static uint8_t g_cbc_dec_iv[16], g_cbc_enc_iv[16];

static void aes_ecb_run(AES_KEY *k, void *in, int size, void *out, int enc)
{
    if (size % 16)
        abort();
    for (int i = 0; i < size; i += 16)
        AES_ecb_encrypt((uint8_t *)in + i, (uint8_t *)out + i, k, enc);
}

void aes_ecb_dec_set_key(const uint8_t key[16])
{
    AES_set_decrypt_key(key, 128, &g_aes_ecb_dec);
}

void aes_ecb_dec(void *in, int size, void *out)
{
    aes_ecb_run(&g_aes_ecb_dec, in, size, out, AES_DECRYPT);
}

void aes_ecb_enc_set_key(const uint8_t key[16])
{
    AES_set_encrypt_key(key, 128, &g_aes_ecb_enc);
}

void aes_ecb_enc(void *in, int size, void *out)
{
    aes_ecb_run(&g_aes_ecb_enc, in, size, out, AES_ENCRYPT);
}

void aes_cbc_dec_set_key_iv(const uint8_t key[16], const uint8_t iv[16])
{
    AES_set_decrypt_key(key, 128, &g_aes_cbc_dec);
    memcpy(g_cbc_dec_iv, iv, 16);
}

void aes_cbc_dec(void *in, int size, void *out)
{
    if (size % 16)
        abort();
    AES_cbc_encrypt(in, out, size, &g_aes_cbc_dec, g_cbc_dec_iv, AES_DECRYPT);
}

void aes_cbc_enc_set_key_iv(const uint8_t key[16], const uint8_t iv[16])
{
    AES_set_encrypt_key(key, 128, &g_aes_cbc_enc);
    memcpy(g_cbc_enc_iv, iv, 16);
}

void aes_cbc_enc(void *in, int size, void *out)
{
    if (size % 16)
        abort();
    AES_cbc_encrypt(in, out, size, &g_aes_cbc_enc, g_cbc_enc_iv, AES_ENCRYPT);
}
