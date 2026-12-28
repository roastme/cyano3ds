// SPDX-License-Identifier: GPL-2.0
#ifndef FAKEVOLD_MD5_H
#define FAKEVOLD_MD5_H

/* One-shot MD5 (RFC 1321) for the ASEC loop-device name md5(container-id).
 * out must point to at least 33 bytes (32 lowercase hex digits + NUL). */
void md5_hex(const char *id, char out[33]);

#endif /* FAKEVOLD_MD5_H */
