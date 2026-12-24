#include "Signature.h"
#include <monocypher-ed25519.h>

bool isSigned(const QByteArray& data, const QByteArray& signature, const QByteArray& publicKey) {
    // RFC 8410: this prefix says Ed25519, and the 32 bytes after it are the key.
    static const QByteArray prefix = QByteArray::fromHex("302a300506032b6570032100");
    const QByteArray key = QByteArray::fromBase64(publicKey);
    if (key.size() != prefix.size() + 32 || !key.startsWith(prefix) || signature.size() != 64) return false;
    const auto bytes = [](const QByteArray& b) { return reinterpret_cast<const uint8_t*>(b.constData()); };
    return crypto_ed25519_check(bytes(signature), bytes(key) + prefix.size(), bytes(data), size_t(data.size())) == 0;
}
