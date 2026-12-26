//
// CPU names in AppleSystemInfo on x86_64 Tahoe.
//
#ifndef RESTRICT_EVENTS_CPU_NAME_HPP
#define RESTRICT_EVENTS_CPU_NAME_HPP

#include <mach-o/loader.h>

namespace CpuName {
	// The private layout has only been checked on Tahoe (Darwin 25).
	static constexpr bool usePrivateTable(int darwin) { return darwin == 25; }

	static constexpr char Image[] = "/System/Library/PrivateFrameworks/AppleSystemInfo.framework/Versions/A/AppleSystemInfo";
	static constexpr size_t MaxName = 48; // includes NUL

	// dyld_all_image_infos and dyld_image_info, 64-bit prefix only.
	struct Images {
		uint32_t version, count;
		uint64_t array;
	};
	struct ImageInfo {
		uint64_t header, path, date;
	};

	// AppleSystemInfo's array of CPU descriptions in __DATA_CONST,__const.
	struct Kind {
		uint32_t major, minor, cores, reserved;
		uint64_t marketing, technical;
	};
	static_assert(sizeof(Kind) == 32, "unexpected CPU description layout");

	static inline bool consumer(const char *name) {
		return !strcmp(name, "system_profiler") || !strcmp(name, "System Information") ||
			!strcmp(name, "AboutExtension") || !strcmp(name, "System Settings") ||
			!strcmp(name, "About This Mac");
	}

	// Only accept the x86_64 shared region. No absolute build-specific offsets.
	static inline bool inCache(uint64_t address, size_t size) {
		constexpr uint64_t end = 0x7FFC00000000ULL;
		return address >= 0x7FF800000000ULL && address < end && size <= end - address;
	}

	struct Table {
		uint64_t address;
		size_t count;
		uint64_t text;
		size_t textSize;
	};

	template <typename Reader>
	static bool findTable(Reader &reader, uint64_t address, Table &table) {
		mach_header_64 header;
		if (!inCache(address, sizeof(header) + 16384) || !reader.read(address, header) ||
			header.magic != MH_MAGIC_64 || header.cputype != CPU_TYPE_X86_64 ||
			header.filetype != MH_DYLIB || !(header.flags & MH_DYLIB_IN_CACHE) ||
			header.ncmds > 128 || header.sizeofcmds > 16384)
			return false;

		uint64_t cursor = address + sizeof(header);
		const auto end = cursor + header.sizeofcmds;
		uint64_t slide = 0;
		bool identified = false;
		for (uint32_t i = 0; i < header.ncmds; ++i) {
			load_command cmd;
			if (end - cursor < sizeof(cmd) || !reader.read(cursor, cmd) ||
				cmd.cmdsize < sizeof(cmd) || cmd.cmdsize > end - cursor)
				return false;
			if (cmd.cmd == LC_ID_DYLIB) {
				dylib_command id;
				char name[sizeof(Image)];
				if (cmd.cmdsize < sizeof(id) + sizeof(name) || !reader.read(cursor, id) ||
					id.dylib.name.offset > cmd.cmdsize - sizeof(name) ||
					!reader.read(cursor + id.dylib.name.offset, name) || memcmp(name, Image, sizeof(name)))
					return false;
				identified = true;
			} else if (cmd.cmd == LC_SEGMENT_64) {
				segment_command_64 seg;
				if (cmd.cmdsize < sizeof(seg) || !reader.read(cursor, seg))
					return false;
				if (!strncmp(seg.segname, "__TEXT", sizeof(seg.segname))) {
					if (table.text || !inCache(seg.vmaddr, seg.vmsize) || seg.vmaddr > address || seg.vmsize > 1024 * 1024 ||
						!inCache(address, seg.vmsize))
						return false;
					slide = address - seg.vmaddr;
					table.text = address;
					table.textSize = seg.vmsize;
				} else if (!strncmp(seg.segname, "__DATA_CONST", sizeof(seg.segname))) {
					if (!table.text || !inCache(seg.vmaddr, seg.vmsize) || seg.vmsize > 65536 ||
						seg.nsects > (cmd.cmdsize - sizeof(seg)) / sizeof(section_64))
						return false;
					for (uint32_t j = 0; j < seg.nsects; ++j) {
						section_64 s;
						if (!reader.read(cursor + sizeof(seg) + j * sizeof(s), s))
							return false;
						if (strncmp(s.sectname, "__const", sizeof(s.sectname)))
							continue;
						if (table.address || s.addr < seg.vmaddr || s.size > seg.vmsize ||
							s.addr - seg.vmaddr > seg.vmsize - s.size || s.size > 128 * sizeof(Kind) ||
							!inCache(s.addr + slide, s.size) || s.addr % alignof(Kind))
							return false;
						table.address = s.addr + slide;
						table.count = s.size / sizeof(Kind);
					}
				}
			}
			cursor += cmd.cmdsize;
		}
		return identified && cursor == end && table.count != 0;
	}

	template <typename Reader>
	static bool locate(Reader &reader, uint64_t infos, Table &table) {
		Images list;
		if (!reader.read(infos, list) || !list.array || list.version < 15 || list.count > 4096 ||
			list.array > UINT64_MAX - list.count * sizeof(ImageInfo))
			return false;
		for (uint32_t i = 0; i < list.count; ++i) {
			ImageInfo item;
			if (!reader.read(list.array + i * sizeof(item), item))
				return false;
			char path[sizeof(Image)];
			if (inCache(item.header, sizeof(mach_header_64)) && reader.read(item.path, path) &&
				!memcmp(path, Image, sizeof(path))) {
				Images after;
				return findTable(reader, item.header, table) && reader.read(infos, after) &&
					after.array == list.array && after.count == list.count;
			}
		}
		return false;
	}

	// Match only the original Intel entry chosen by calculatePatchedBrandString.
	// Unsupported counts use the 28-core Xeon row, as in the legacy path.
	template <typename Reader>
	static bool select(Reader &reader, const Table &table, const char *original, size_t length,
		uint32_t cores, uint64_t &address, Kind &kind) {
		if (!cores || !length || length > MaxName || original[length - 1])
			return false;
		for (size_t i = 0; i < table.count; ++i) {
			Kind row;
			const auto at = table.address + i * sizeof(row);
			if (!reader.read(at, row) || !row.marketing)
				break;
			if ((row.major != 6 && row.major != 15) || row.reserved || row.technical ||
				(row.cores != cores && !(row.major == 15 && row.cores == 28)) ||
				row.marketing < table.text || table.textSize < length ||
				row.marketing - table.text > table.textSize - length)
				continue;
			char label[MaxName];
			if (reader.bytes(row.marketing, label, length) && !memcmp(label, original, length)) {
				kind = row;
				address = at;
				return true;
			}
		}
		return false;
	}
}
#endif
