#pragma once
#include <QByteArray>

// Whether `signature` (64 bytes) is a valid Ed25519 signature of `data`. `publicKey` is the base64 text of a
// PEM public key, as `openssl pkey -pubout` prints it.
bool isSigned(const QByteArray& data, const QByteArray& signature, const QByteArray& publicKey);
