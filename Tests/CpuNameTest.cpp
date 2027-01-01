// Build on Intel Tahoe with clang++ -std=c++14 -framework CoreFoundation.
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <assert.h>
#include <stdio.h>
#include <sys/sysctl.h>
#include <mach-o/dyld_images.h>
#include "../RestrictEvents/CpuName.cpp"

using namespace CpuName;

static Table currentTable() {
	task_dyld_info_data_t dyld {};
	mach_msg_type_number_t count = TASK_DYLD_INFO_COUNT;
	assert(task_info(mach_task_self(), TASK_DYLD_INFO, reinterpret_cast<task_info_t>(&dyld), &count) == KERN_SUCCESS);
	Current reader;
	Table table {};
	assert(locate(reader, dyld.all_image_info_addr, table));
	return table;
}

static void checkPrivateReadOnly(uint64_t address) {
	mach_vm_address_t start = address;
	mach_vm_size_t size = 0;
	natural_t depth = 32;
	vm_region_submap_info_data_64_t data {};
	mach_msg_type_number_t n = VM_REGION_SUBMAP_INFO_COUNT_64;
	assert(region(mach_task_self(), &start, &size, &depth,
		reinterpret_cast<vm_region_recurse_info_t>(&data), &n) == KERN_SUCCESS);
	assert(start <= address && address - start < size);
	assert(data.protection == VM_PROT_READ && !(data.max_protection & VM_PROT_EXECUTE));
	assert(data.share_mode == SM_PRIVATE);
}

static void testStockTable() {
	static constexpr char names[] = "28-Core Intel Xeon W\0" "6-Core Intel Core i9";
	constexpr char stock[] = "28-Core Intel Xeon W";
	Kind rows[] {{15, 2, 28, 0, reinterpret_cast<uintptr_t>(names), 0}, {}};
	Table t {reinterpret_cast<uintptr_t>(rows), 2, rows[0].marketing, sizeof(names)};
	Kind row {};
	uint64_t address {};
	Current reader;
	assert(select(reader, t, stock, sizeof(stock), 20, address, row));
	assert(address == t.address && row.cores == 28);
	assert(select(reader, t, stock, sizeof(stock), 28, address, row));
	assert(!select(reader, t, stock, sizeof(stock), 0, address, row));
	t.textSize = sizeof(stock) - 1;
	assert(!select(reader, t, stock, sizeof(stock), 20, address, row));
	t.textSize = sizeof(names);
	rows[0].technical = 1;
	assert(!select(reader, t, stock, sizeof(stock), 20, address, row));
	rows[0].technical = 0;
	rows[0].major = 16;
	assert(!select(reader, t, stock, sizeof(stock), 20, address, row));
}

int main(int argc, char **argv) {
	static_assert(usePrivateTable(25) && !usePrivateTable(24) && !usePrivateTable(26), "Tahoe only");
	testStockTable();
	static_assert(sizeof(ImageInfo) == sizeof(dyld_image_info), "dyld image layout");
	assert(consumer("system_profiler") && consumer("AboutExtension") && consumer("System Information"));
	assert(!consumer("NVControl") && !consumer("system_profiler_helper"));
	assert(!inCache(0, 1) && !inCache(UINT64_MAX, 1));
	Images invalid {17, 4097, 1};
	Current reader;
	Table unused {};
	assert(!locate(reader, reinterpret_cast<uintptr_t>(&invalid), unused));
	void *asi = dlopen(Image, RTLD_LAZY);
	assert(asi);
	auto table = currentTable();
	printf("AppleSystemInfo: %zu table slots\n", table.count);
	const auto rows = reinterpret_cast<const Kind *>(table.address);
	uint32_t cores = 0;
	size_t len = sizeof(cores);
	assert(sysctlbyname("machdep.cpu.core_count", &cores, &len, nullptr, 0) == 0);
	// A machine running the old kext may already display its NVRAM label.
	// Pass that label as the first argument when testing on such a machine.
	const char *original = argc > 1 ? argv[1] : "28-Core Intel Xeon W";
	const char *label = argc > 2 ? argv[2] : "Custom processor label for testing";
	assert(strlen(label) < MaxName);
	Kind row {};
	uint64_t address = 0;
	assert(select(reader, table, original, strlen(original) + 1, cores, address, row));
	auto slot = (address - table.address) / sizeof(Kind);
	Kind before[128];
	memcpy(before, rows, table.count * sizeof(Kind));
	char text[4096];
	auto literal = reinterpret_cast<const void *>(row.marketing & ~4095ULL);
	memcpy(text, literal, sizeof(text));
	assert(!apply(original, strlen(original) + 1, cores, "", 1));
	assert(!apply(original, strlen(original) + 1, cores, label, MaxName + 1));
	assert(!apply("no match", sizeof("no match"), cores, label, strlen(label) + 1));
	assert(!memcmp(before, rows, table.count * sizeof(Kind)));
	assert(apply(original, strlen(original) + 1, cores, label, strlen(label) + 1));
	assert(!apply(original, strlen(original) + 1, cores, label, strlen(label) + 1));
	checkPrivateReadOnly(address);
	checkPrivateReadOnly(rows[slot].marketing);
	assert(rows[slot].marketing != row.marketing);
	assert(rows[slot].cores == cores && !strcmp(reinterpret_cast<const char *>(rows[slot].marketing), label));
	before[slot].marketing = rows[slot].marketing;
	before[slot].cores = cores;
	assert(!memcmp(before, rows, table.count * sizeof(Kind)));
	assert(!memcmp(text, literal, sizeof(text)));
	auto copyKind = reinterpret_cast<CFStringRef (*)(bool)>(dlsym(asi, "ASI_CopyCPUKind"));
	auto copyDescription = reinterpret_cast<CFStringRef (*)()>(dlsym(asi, "ASI_CopyCurrentCPUDescription"));
	auto formatted = reinterpret_cast<CFStringRef (*)(uint32_t)>(dlsym(asi, "ASI_GetCurrentCPUDescriptionWithFormat"));
	assert(copyKind && copyDescription && formatted);
	auto name = copyKind(false);
	auto description = copyDescription();
	char value[256];
	assert(name && CFStringGetCString(name, value, sizeof(value), kCFStringEncodingUTF8));
	assert(!strcmp(label, value));
	assert(description && CFStringGetCString(description, value, sizeof(value), kCFStringEncodingUTF8));
	printf("AppleSystemInfo: %s\n", value);
	assert(strstr(value, label));
	auto summary = formatted(0);
	assert(summary && CFStringGetCString(summary, value, sizeof(value), kCFStringEncodingUTF8));
	assert(strstr(value, label));
	CFRelease(name);
	CFRelease(description);
	return 0;
}
