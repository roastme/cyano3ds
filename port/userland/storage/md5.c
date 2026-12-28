// SPDX-License-Identifier: GPL-2.0
/*
 * Self-contained one-shot MD5 (RFC 1321), constants as in the kernel's
 * crypto/md5.c.  Stock vold names the loop stack md5(container-id) in hex;
 * we must match.
 */
#include <stdint.h>
#include <string.h>

#include "md5.h"

static const uint32_t md5_k[64] = {
	0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee,
	0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
	0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
	0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
	0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
	0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
	0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
	0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
	0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
	0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
	0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
	0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
	0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039,
	0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
	0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
	0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
static const unsigned char md5_s[64] = {
	7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
	5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
	4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
	6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

#define ROTL(x, s)	(((x) << (s)) | ((x) >> (32 - (s))))
#define F1(x, y, z)	(z ^ ((x) & ((y) ^ (z))))
#define F2(x, y, z)	F1(z, x, y)
#define F3(x, y, z)	((x) ^ (y) ^ (z))
#define F4(x, y, z)	((y) ^ ((x) | ~(z)))

static void md5_block(uint32_t h[4], const unsigned char *p)
{
	uint32_t w[16], a = h[0], b = h[1], c = h[2], d = h[3], f;
	unsigned int i, idx;

	for (i = 0; i < 16; i++)
		w[i] = (uint32_t)p[i * 4] | ((uint32_t)p[i * 4 + 1] << 8) |
		       ((uint32_t)p[i * 4 + 2] << 16) | ((uint32_t)p[i * 4 + 3] << 24);
	for (i = 0; i < 64; i++) {
		if (i < 16) {
			idx = i;
			f = F1(b, c, d);
		} else if (i < 32) {
			idx = (5 * i + 1) % 16;
			f = F2(b, c, d);
		} else if (i < 48) {
			idx = (3 * i + 5) % 16;
			f = F3(b, c, d);
		} else {
			idx = (7 * i) % 16;
			f = F4(b, c, d);
		}
		f += a + md5_k[i] + w[idx];
		a = d;
		d = c;
		c = b;
		b += ROTL(f, md5_s[i]);
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
}

void md5_hex(const char *id, char out[33])
{
	uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
	static const char digits[] = "0123456789abcdef";
	unsigned char tail[128];
	size_t len = strlen(id), tailn, i;
	uint64_t bits = (uint64_t)len * 8;

	while (len >= 64) {
		md5_block(h, (const unsigned char *)id);
		id += 64;
		len -= 64;
	}
	memset(tail, 0, sizeof(tail));
	memcpy(tail, id, len);
	tail[len] = 0x80;
	tailn = len < 56 ? 64 : 128;
	for (i = 0; i < 8; i++)
		tail[tailn - 8 + i] = (unsigned char)(bits >> (8 * i));
	md5_block(h, tail);
	if (tailn == 128)
		md5_block(h, tail + 64);
	for (i = 0; i < 4; i++) {
		unsigned int j;

		for (j = 0; j < 4; j++) {
			unsigned char byte = (unsigned char)(h[i] >> (8 * j));

			*out++ = digits[byte >> 4];
			*out++ = digits[byte & 0x0f];
		}
	}
	*out = '\0';
}
