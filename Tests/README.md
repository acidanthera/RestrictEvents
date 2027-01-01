# Testing CPU labels on Intel Tahoe

Build with the project’s normal Lilu and MacKernelSDK dependencies. Build the separate test on an x86_64 Intel Mac running Darwin 25. It calls AppleSystemInfo in its own process. It does not load a kext.

```sh
clang++ -std=c++14 -O2 -Wall -Wextra -Werror -framework CoreFoundation Tests/CpuNameTest.cpp -o build/CpuNameTest
build/CpuNameTest '28-Core Intel Xeon W' 'Custom processor label for testing'
```

Pass the original marketing string for the test machine as the first argument. On machines already using the old CPU-name patch this may be the existing custom label. Use a distinguishable test label. The check covers the lookup, private mapping, permissions, adjacent entries, repeat calls and the two AppleSystemInfo description APIs. The 20-core fallback is also exercised with a stock table fixture.

## Boot verification

Keep a known bootable copy of the original kext. Record its Mach-O UUID and the UUID of the candidate. Leave CPU settings and other kexts unchanged. After starting with the candidate, confirm the loaded UUID, inspect the CPU name in System Information and About, and repeat the following checks.

- Run `system_profiler SPHardwareDataType` and compare the processor name to the requested label.
- Check that `sysctl machdep.cpu.core_count` has not changed.
- Check the original shared-cache CPU literal and adjacent strings against the same build's pristine image before and after these queries. Use the image-specific offset.
- Reopen applications that previously encountered the page-in error. Check for new APFS hash errors on that same file and offset, and look for new crash reports.

A successful host test does not verify kernel callback registration or a cold boot.
