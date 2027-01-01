//
// Apply the CPU label to the requesting process's non-executable data only.
// The two Tahoe readers (AboutExtension and SPPlatformReporter) both ask
// AppleSystemInfo for the CPU kind. It reads machdep.cpu.core_count just
// before walking its table. Leave the value of that sysctl unchanged.
//
#ifdef KERNEL
#include <Headers/kern_api.hpp>
#include <Headers/plugin_start.hpp>
#include <libkern/copyio.h>
#include <mach/task.h>
#include <mach/mach_vm.h>
#include <sys/proc.h>
#include <sys/vm.h>
#include "SoftwareUpdate.hpp"
#else
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <string.h>
#endif
#include "CpuName.hpp"

namespace CpuName {
#ifdef KERNEL
	static vm_map_t (*activeMap)();
	static vm_map_t (*taskMap)(task_t);
	static decltype(&task_info) info;
	static decltype(&mach_vm_region_recurse) region;
	static decltype(&mach_vm_protect) protect;
	static decltype(&mach_vm_allocate) allocate;
	static decltype(&mach_vm_deallocate) deallocate;
#else
	// The integration test uses the same lookup and update on its own task.
	static constexpr auto info = task_info;
	static constexpr auto region = mach_vm_region_recurse;
	static constexpr auto protect = mach_vm_protect;
	static constexpr auto allocate = mach_vm_allocate;
	static constexpr auto deallocate = mach_vm_deallocate;
#endif

	struct Current {
		bool bytes(uint64_t address, void *out, size_t length) const {
#ifdef KERNEL
			return copyin(address, out, length) == 0;
#else
			mach_vm_size_t copied = 0;
			return mach_vm_read_overwrite(mach_task_self(), address, length,
				reinterpret_cast<uintptr_t>(out), &copied) == KERN_SUCCESS && copied == length;
#endif
		}

		template <typename T> bool read(uint64_t address, T &out) const {
			return bytes(address, &out, sizeof(out));
		}
	};

	// Do not change the protections of executable, shared-writable or unfamiliar
	// mappings. The private name lives as long as this process's table.
	static bool apply(const char *original, size_t length, uint32_t cores, const char *label, size_t size) {
		if (size < 2 || size > MaxName || label[size - 1] || !label[0])
			return false;
#ifdef KERNEL
		auto task = current_task();
		auto map = activeMap();
		if (!map || map != taskMap(task))
			return false;
#else
		auto task = mach_task_self();
		auto map = task;
#endif
		task_dyld_info_data_t dyld {};
		mach_msg_type_number_t count = TASK_DYLD_INFO_COUNT;
		if (info(task, TASK_DYLD_INFO, reinterpret_cast<task_info_t>(&dyld), &count) != KERN_SUCCESS ||
			count != TASK_DYLD_INFO_COUNT || dyld.all_image_info_format != TASK_DYLD_ALL_IMAGE_INFO_64 ||
			dyld.all_image_info_size < sizeof(Images))
			return false;
		Current reader;
		Table table {};
		Kind row {};
		uint64_t at = 0;
		if (!locate(reader, dyld.all_image_info_addr, table) ||
			!select(reader, table, original, length, cores, at, row))
			return false;

		constexpr mach_vm_size_t pageSize = 4096;
		const mach_vm_address_t page = at & ~(pageSize - 1);
		if (at + sizeof(row) > page + pageSize)
			return false;
		mach_vm_address_t start = page;
		mach_vm_size_t span = 0;
		vm_region_submap_info_data_64_t data {};
		natural_t depth = 32;
		count = VM_REGION_SUBMAP_INFO_COUNT_64;
		constexpr auto rw = VM_PROT_READ | VM_PROT_WRITE;
		if (region(map, &start, &span, &depth, reinterpret_cast<vm_region_recurse_info_t>(&data), &count) != KERN_SUCCESS ||
			start > page || span < pageSize || page - start > span - pageSize ||
			data.is_submap || data.share_mode != SM_COW || data.protection != VM_PROT_READ || data.max_protection != rw)
			return false;

		mach_vm_address_t name = 0;
		if (allocate(map, &name, pageSize, VM_FLAGS_ANYWHERE) != KERN_SUCCESS)
			return false;
#ifdef KERNEL
		bool ready = copyout(label, name, size) == 0;
#else
		memcpy(reinterpret_cast<void *>(name), label, size);
		bool ready = true;
#endif
		Kind check {};
		if (!ready || protect(map, name, pageSize, true, VM_PROT_READ) != KERN_SUCCESS ||
			!reader.read(at, check) || memcmp(&check, &row, sizeof(row)) ||
			protect(map, page, pageSize, false, rw) != KERN_SUCCESS) {
			deallocate(map, name, pageSize);
			return false;
		}

		// Publish the label before making the fallback row match the real
		// core count. No writes to __TEXT, adjacent strings or the file pager.
		const uint64_t marketing = at + __builtin_offsetof(Kind, marketing);
		const uint64_t number = at + __builtin_offsetof(Kind, cores);
#ifdef KERNEL
		bool published = copyout(&name, marketing, sizeof(name)) == 0;
		bool updated = published && (cores == row.cores || copyout(&cores, number, sizeof(cores)) == 0);
		if (!published)
			deallocate(map, name, pageSize);
#else
		memcpy(reinterpret_cast<void *>(marketing), &name, sizeof(name));
		if (cores != row.cores)
			memcpy(reinterpret_cast<void *>(number), &cores, sizeof(cores));
		bool updated = true;
#endif
		// Unnesting a shared-region page can reset its maximum protections.
		auto restored = protect(map, page, pageSize, false, VM_PROT_READ);
		auto limited = protect(map, page, pageSize, true, rw);
		return updated && restored == KERN_SUCCESS && limited == KERN_SUCCESS;
	}

#ifdef KERNEL
	static sysctl_oid *coreCount;
	static mach_vm_address_t originalHandler;
	static const char *stock, *custom;
	static size_t stockSize, customSize;
	static uint32_t cpuCores;
	// Never wait for another thread while touching pageable user data.
	static uint32_t updating[64];

	static int cpuInfo(sysctl_oid *oid, void *arg1, int arg2, sysctl_req *req) {
		int result = FunctionCast(cpuInfo, originalHandler)(oid, arg1, arg2, req);
		if (!result && oid == coreCount && req->oldptr && req->oldidx == sizeof(uint32_t) && !req->newptr &&
			req->p == current_proc() && proc_is64bit(req->p)) {
			char name[64] {};
			proc_selfname(name, sizeof(name));
			if (consumer(name)) {
				auto &busy = updating[static_cast<unsigned>(proc_pid(req->p)) % arrsize(updating)];
				if (!__atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) {
					bool changed = apply(stock, stockSize, cpuCores, custom, customSize);
					__atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
					if (changed)
						DBGLOG("rev", "using private CPU description in %s", name);
				}
			}
		}
		return result;
	}

	bool start(KernelPatcher &patcher, const char *original, size_t length, uint32_t cores, const char *label, size_t size) {
		KernelPatcher::SolveRequest symbols[] {
			{"_current_map", activeMap}, {"_get_task_map", taskMap}, {"_task_info", info},
			{"_mach_vm_region_recurse", region}, {"_mach_vm_protect", protect},
			{"_mach_vm_allocate", allocate}, {"_mach_vm_deallocate", deallocate}
		};
		if (!patcher.solveMultiple(KernelPatcher::KernelID, symbols, 0, UINTPTR_MAX))
			return false;
		coreCount = findCoreCount(patcher);
		if (!coreCount || !coreCount->oid_handler || (coreCount->oid_kind & CTLTYPE) != CTLTYPE_INT ||
			coreCount->oid_arg2 != sizeof(uint32_t))
			return false;
		stock = original;
		stockSize = length;
		cpuCores = cores;
		custom = label;
		customSize = size;
		KernelPatcher::RouteRequest route(nullptr, cpuInfo, originalHandler);
		route.from = reinterpret_cast<mach_vm_address_t>(coreCount->oid_handler);
		return patcher.routeMultiple(KernelPatcher::KernelID, &route, 1);
	}
#endif
}
