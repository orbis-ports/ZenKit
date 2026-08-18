// Copyright © 2023 GothicKit Contributors.
// SPDX-License-Identifier: MIT
#pragma once
#include "zenkit/Logger.hh"
#include "zenkit/Stream.hh"

#include <cstddef>
#include <cstdint>

namespace zenkit::detail {
	/// \brief Calculates the position a seek operation moves to, without bounding it.
	ZKINT inline std::size_t seek_internal(std::size_t pos, std::size_t end, ssize_t off, Whence whence) {
		auto new_position = static_cast<ssize_t>(pos);

		switch (whence) {
		case Whence::BEG:
			new_position = off;
			break;
		case Whence::CUR:
			new_position = new_position + off;
			break;
		case Whence::END:
			new_position = static_cast<ssize_t>(end) + off;
			break;
		}

		return static_cast<std::size_t>(new_position);
	}
} // namespace zenkit::detail

#ifndef _MSC_VER
	#define ZKLOGT(...) zenkit::Logger::log(zenkit::LogLevel::TRACE, __VA_ARGS__)
	#define ZKLOGD(...) zenkit::Logger::log(zenkit::LogLevel::DEBUG, __VA_ARGS__)
	#define ZKLOGI(...) zenkit::Logger::log(zenkit::LogLevel::INFO, __VA_ARGS__)
	#define ZKLOGW(...) zenkit::Logger::log(zenkit::LogLevel::WARNING, __VA_ARGS__)
	#define ZKLOGE(...) zenkit::Logger::log(zenkit::LogLevel::ERROR, __VA_ARGS__)
#else
	#define ZKLOGT(...) zenkit::Logger::log(zenkit::LogLevel::TRACE, ##__VA_ARGS__)
	#define ZKLOGD(...) zenkit::Logger::log(zenkit::LogLevel::DEBUG, ##__VA_ARGS__)
	#define ZKLOGI(...) zenkit::Logger::log(zenkit::LogLevel::INFO, ##__VA_ARGS__)
	#define ZKLOGW(...) zenkit::Logger::log(zenkit::LogLevel::WARNING, ##__VA_ARGS__)
	#define ZKLOGE(...) zenkit::Logger::log(zenkit::LogLevel::ERROR, ##__VA_ARGS__)
#endif
