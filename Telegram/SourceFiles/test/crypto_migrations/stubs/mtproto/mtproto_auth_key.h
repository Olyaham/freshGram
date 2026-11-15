#pragma once

#include "core/application.h"

#include <openssl/aes.h>
#include <openssl/sha.h>

#include <cstring>

namespace openssl {

template<size_t N, size_t M>
void Sha1To(
		std::array<uint8_t, N> &output,
		const std::array<uint8_t, M> &input) {
	SHA1(input.data(), input.size(), output.data());
}

} // namespace openssl
