// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

#include "platform/observe_debug_images.h"

#if defined(_WIN32)
#include "platform/observe_pe_images.h"
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <limits>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#elif defined(__linux__)
#include <elf.h>
#include <link.h>
#include <unistd.h>
#endif

namespace observe::platform {
namespace {

constexpr std::array<char, 16> kHexDigits = {
	'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
};

[[nodiscard]] std::string format_uuid_bytes(std::span<const uint8_t, 16> raw) {
	std::string output;
	output.reserve(36U);
	for (std::size_t index = 0U; index < raw.size(); ++index) {
		if (index == 4U || index == 6U || index == 8U || index == 10U) {
			output.push_back('-');
		}
		output.push_back(kHexDigits[(raw[index] >> 4U) & 0x0FU]);
		output.push_back(kHexDigits[raw[index] & 0x0FU]);
	}
	return output;
}

#if defined(__linux__)
struct ElfEnumerateContext {
	std::vector<core::DebugImageRecord> *images = nullptr;
	std::size_t max_images = 0U;
	std::string self_executable_path;
};

[[nodiscard]] std::string read_self_executable_path() {
	std::array<char, 4096> buffer{};
	const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1U);
	if (length <= 0) {
		return {};
	}
	return std::string(buffer.data(), static_cast<std::size_t>(length));
}

[[nodiscard]] constexpr std::size_t align_note_size(std::size_t value,
													std::size_t alignment) noexcept {
	const std::size_t mask = (alignment == 8U) ? 7U : 3U;
	if (value > std::numeric_limits<std::size_t>::max() - mask) {
		return std::numeric_limits<std::size_t>::max();
	}
	return (value + mask) & ~mask;
}

[[nodiscard]] bool extract_gnu_build_id_from_note(const uint8_t *note_base, std::size_t note_size,
												  std::size_t note_align,
												  std::vector<uint8_t> &build_id_out) {
	if (note_base == nullptr || note_size < sizeof(ElfW(Nhdr))) {
		return false;
	}

	const std::size_t align = (note_align == 8U) ? 8U : 4U;
	std::size_t offset = 0U;
	while (offset + sizeof(ElfW(Nhdr)) <= note_size) {
		ElfW(Nhdr) header{};
		std::memcpy(&header, note_base + offset, sizeof(header));
		offset += sizeof(ElfW(Nhdr));

		const std::size_t name_size = static_cast<std::size_t>(header.n_namesz);
		const std::size_t desc_size = static_cast<std::size_t>(header.n_descsz);
		const std::size_t aligned_name = align_note_size(name_size, align);
		const std::size_t aligned_desc = align_note_size(desc_size, align);

		if (aligned_name == std::numeric_limits<std::size_t>::max() ||
			aligned_desc == std::numeric_limits<std::size_t>::max() ||
			aligned_name > note_size - offset) {
			break;
		}
		const uint8_t *name_ptr = note_base + offset;
		offset += aligned_name;

		if (desc_size > note_size - offset) {
			break;
		}
		const uint8_t *desc_ptr = note_base + offset;

		const bool is_gnu_name = (name_size == 4U && std::memcmp(name_ptr, "GNU\0", 4U) == 0) ||
								 (name_size == 3U && std::memcmp(name_ptr, "GNU", 3U) == 0);
		if (header.n_type == NT_GNU_BUILD_ID && is_gnu_name && desc_size >= 16U) {
			build_id_out.assign(desc_ptr, desc_ptr + desc_size);
			return true;
		}

		if (aligned_desc > note_size - offset) {
			break;
		}
		offset += aligned_desc;
	}
	return false;
}

int dl_iterate_callback(struct dl_phdr_info *info, std::size_t /*size*/, void *user_data) {
	auto *context = static_cast<ElfEnumerateContext *>(user_data);
	if (context == nullptr || context->images == nullptr) {
		return 1;
	}
	if (context->images->size() >= context->max_images) {
		return 1;
	}
	if (info == nullptr || info->dlpi_phdr == nullptr || info->dlpi_phnum == 0U) {
		return 0;
	}

	bool found_load = false;
	uint64_t min_vaddr = std::numeric_limits<uint64_t>::max();
	uint64_t max_end_vaddr = 0U;
	std::vector<uint8_t> build_id;
	bool found_build_id = false;

	for (ElfW(Half) index = 0U; index < info->dlpi_phnum; ++index) {
		const ElfW(Phdr) &phdr = info->dlpi_phdr[index];
		if (phdr.p_type == PT_LOAD) {
			const uint64_t vaddr = static_cast<uint64_t>(phdr.p_vaddr);
			const uint64_t memsz = static_cast<uint64_t>(phdr.p_memsz);
			if (memsz == 0U || vaddr > std::numeric_limits<uint64_t>::max() - memsz) {
				continue;
			}
			const uint64_t end_vaddr = vaddr + memsz;
			if (!found_load) {
				min_vaddr = vaddr;
				max_end_vaddr = end_vaddr;
				found_load = true;
			} else {
				min_vaddr = std::min(min_vaddr, vaddr);
				max_end_vaddr = std::max(max_end_vaddr, end_vaddr);
			}
		} else if (phdr.p_type == PT_NOTE && !found_build_id && phdr.p_memsz > 0U) {
			const uintptr_t note_addr =
				static_cast<uintptr_t>(info->dlpi_addr) + static_cast<uintptr_t>(phdr.p_vaddr);
			const auto *note_ptr = reinterpret_cast<const uint8_t *>(note_addr);
			found_build_id =
				extract_gnu_build_id_from_note(note_ptr, static_cast<std::size_t>(phdr.p_memsz),
											   static_cast<std::size_t>(phdr.p_align), build_id);
		}
	}

	if (!found_load || !found_build_id || max_end_vaddr <= min_vaddr) {
		return 0;
	}

	const std::optional<std::string> debug_id = format_elf_build_id_to_debug_uuid(build_id);
	if (!debug_id.has_value()) {
		return 0;
	}

	core::DebugImageRecord record;
	record.type = "elf";
	record.debug_id = *debug_id;
	record.code_id = format_code_id_hex(build_id);
	if (info->dlpi_name != nullptr && info->dlpi_name[0] != '\0') {
		record.code_file = info->dlpi_name;
	} else {
		record.code_file = context->self_executable_path;
	}
	record.image_address = static_cast<uint64_t>(info->dlpi_addr) + min_vaddr;
	record.image_size = max_end_vaddr - min_vaddr;
	record.image_vm_address = min_vaddr;
	context->images->push_back(std::move(record));
	return 0;
}
#endif

} // namespace

std::optional<std::string> format_elf_build_id_to_debug_uuid(std::span<const uint8_t> build_id) {
	if (build_id.size() < 16U) {
		return std::nullopt;
	}

	return format_windows_guid(build_id.first<16>());
}

std::string format_windows_guid(std::span<const uint8_t, 16> build_id) {
	std::array<uint8_t, 16> raw{};
	// Field 1: 4-byte little-endian -> big-endian UUID bytes [0:4].
	raw[0] = build_id[3];
	raw[1] = build_id[2];
	raw[2] = build_id[1];
	raw[3] = build_id[0];
	// Field 2: 2-byte little-endian -> big-endian UUID bytes [4:6].
	raw[4] = build_id[5];
	raw[5] = build_id[4];
	// Field 3: 2-byte little-endian -> big-endian UUID bytes [6:8].
	raw[6] = build_id[7];
	raw[7] = build_id[6];
	// Field 4: 8-byte big-endian -> UUID bytes [8:16].
	std::copy(build_id.begin() + 8, build_id.begin() + 16, raw.begin() + 8);

	return format_uuid_bytes(raw);
}

std::string format_macho_uuid_to_debug_uuid(std::span<const uint8_t, 16> uuid_bytes) {
	return format_uuid_bytes(uuid_bytes);
}

std::string format_code_id_hex(std::span<const uint8_t> raw_bytes) {
	std::string output;
	output.reserve(raw_bytes.size() * 2U);
	for (const uint8_t byte : raw_bytes) {
		output.push_back(kHexDigits[(byte >> 4U) & 0x0FU]);
		output.push_back(kHexDigits[byte & 0x0FU]);
	}
	return output;
}

std::optional<std::string> normalize_debug_uuid(std::string_view input) {
	if (input.size() != 36U) {
		return std::nullopt;
	}
	std::string normalized;
	normalized.reserve(36U);
	for (std::size_t index = 0U; index < input.size(); ++index) {
		const char ch = input[index];
		if (index == 8U || index == 13U || index == 18U || index == 23U) {
			if (ch != '-') {
				return std::nullopt;
			}
			normalized.push_back('-');
			continue;
		}
		if (std::isxdigit(static_cast<unsigned char>(ch)) == 0) {
			return std::nullopt;
		}
		normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
	}
	return normalized;
}

std::vector<core::DebugImageRecord> enumerate_loaded_debug_images(std::size_t max_images) {
	std::vector<core::DebugImageRecord> images;
	const std::size_t effective_max = std::min(max_images, kDefaultMaxDebugImages);
	if (effective_max == 0U) {
		return images;
	}

#if defined(__APPLE__)
	const uint32_t total_count = _dyld_image_count();
	images.reserve(std::min<std::size_t>(total_count, effective_max));

	for (uint32_t image_index = 0U; image_index < total_count && images.size() < effective_max;
		 ++image_index) {
		const struct mach_header *raw_header = _dyld_get_image_header(image_index);
		if (raw_header == nullptr) {
			continue;
		}

		const intptr_t vmaddr_slide = _dyld_get_image_vmaddr_slide(image_index);
		const char *image_name = _dyld_get_image_name(image_index);

		const uint8_t *cmd_cursor = nullptr;
		uint32_t ncmds = 0U;
		uint32_t sizeofcmds = 0U;
		bool is_64bit = false;

		if (raw_header->magic == MH_MAGIC_64) {
			const auto *header64 = reinterpret_cast<const struct mach_header_64 *>(raw_header);
			cmd_cursor =
				reinterpret_cast<const uint8_t *>(header64) + sizeof(struct mach_header_64);
			ncmds = header64->ncmds;
			sizeofcmds = header64->sizeofcmds;
			is_64bit = true;
		} else if (raw_header->magic == MH_MAGIC) {
			cmd_cursor = reinterpret_cast<const uint8_t *>(raw_header) + sizeof(struct mach_header);
			ncmds = raw_header->ncmds;
			sizeofcmds = raw_header->sizeofcmds;
			is_64bit = false;
		} else {
			continue;
		}

		bool found_uuid = false;
		std::array<uint8_t, 16> uuid_bytes{};
		bool found_text = false;
		uint64_t text_vmaddr = 0U;
		uint64_t text_vmsize = 0U;

		std::size_t offset = 0U;
		for (uint32_t cmd_index = 0U; cmd_index < ncmds; ++cmd_index) {
			if (offset + sizeof(struct load_command) > sizeofcmds) {
				break;
			}
			struct load_command load_cmd = {};
			std::memcpy(&load_cmd, cmd_cursor + offset, sizeof(load_cmd));
			if (load_cmd.cmdsize < sizeof(struct load_command) ||
				load_cmd.cmdsize > sizeofcmds - offset) {
				break;
			}

			if (load_cmd.cmd == LC_UUID && load_cmd.cmdsize >= sizeof(struct uuid_command)) {
				struct uuid_command uuid_cmd = {};
				std::memcpy(&uuid_cmd, cmd_cursor + offset, sizeof(uuid_cmd));
				std::memcpy(uuid_bytes.data(), uuid_cmd.uuid, uuid_bytes.size());
				found_uuid = true;
			} else if (is_64bit && load_cmd.cmd == LC_SEGMENT_64 &&
					   load_cmd.cmdsize >= sizeof(struct segment_command_64)) {
				struct segment_command_64 seg = {};
				std::memcpy(&seg, cmd_cursor + offset, sizeof(seg));
				if (std::strncmp(seg.segname, "__TEXT", 16) == 0) {
					text_vmaddr = seg.vmaddr;
					text_vmsize = seg.vmsize;
					found_text = true;
				}
			} else if (!is_64bit && load_cmd.cmd == LC_SEGMENT &&
					   load_cmd.cmdsize >= sizeof(struct segment_command)) {
				struct segment_command seg = {};
				std::memcpy(&seg, cmd_cursor + offset, sizeof(seg));
				if (std::strncmp(seg.segname, "__TEXT", 16) == 0) {
					text_vmaddr = static_cast<uint64_t>(seg.vmaddr);
					text_vmsize = static_cast<uint64_t>(seg.vmsize);
					found_text = true;
				}
			}

			offset += load_cmd.cmdsize;
		}

		if (!found_uuid || !found_text || text_vmsize == 0U) {
			continue;
		}

		core::DebugImageRecord record;
		record.type = "macho";
		record.debug_id = format_macho_uuid_to_debug_uuid(uuid_bytes);
		record.code_id = format_code_id_hex(uuid_bytes);
		if (image_name != nullptr) {
			record.code_file = image_name;
		}
		record.image_address =
			text_vmaddr + static_cast<uint64_t>(static_cast<uintptr_t>(vmaddr_slide));
		record.image_size = text_vmsize;
		record.image_vm_address = text_vmaddr;
		images.push_back(std::move(record));
	}
#elif defined(__linux__)
	ElfEnumerateContext context{
		.images = &images,
		.max_images = effective_max,
		.self_executable_path = read_self_executable_path(),
	};
	::dl_iterate_phdr(dl_iterate_callback, &context);
#elif defined(_WIN32)
	auto view = acquire_pe_images();
	if (view) {
		const auto count = std::min(effective_max, view->images.size());
		images.assign(view->images.begin(), view->images.begin() + count);
		if (!view.current())
			images.clear();
	}
#endif

	return images;
}

std::optional<std::size_t>
find_debug_image_for_address(std::span<const core::DebugImageRecord> images,
							 uint64_t instruction_address) noexcept {
	for (std::size_t index = 0U; index < images.size(); ++index) {
		const core::DebugImageRecord &image = images[index];
		if (image.image_size == 0U) {
			continue;
		}
		if (instruction_address >= image.image_address &&
			instruction_address - image.image_address < image.image_size) {
			return index;
		}
	}
	return std::nullopt;
}

} // namespace observe::platform
