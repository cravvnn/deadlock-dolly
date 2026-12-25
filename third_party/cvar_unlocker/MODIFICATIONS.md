# Bundled cvar unlocker modifications

- `unlocker-build-6965.patch` (apply after 6962): adds the exact reviewed 6965
  server (`ca17da04...`) paired with the unchanged reviewed
  6938/6940/6942/6947/6950/6953/6954/6956/6957/6959/6960/6961/6962 Tier0 binary (`f5567818...`) and
  its relocated Config001 secondary table and methods (`0x2d1fcb8`; slots
  `0xa94df4`/`0xa94e00`/`0xa90070`, all three complete method bodies
  `0xa8ac20`/`0xa8aca0`/`0xa90070` masked-equal to 6915). The Tier0 `CCvar`
  table (`0x313208`), all 14 adapter slots (`cvar_slots_6938.inc`), and
  `DollySafeGetConVarData` slot-43 bounds checking remain unchanged. Earlier
  accepted pairs, secure-mode rejection, and owned-command shutdown behavior
  remain intact. Three compiled CTest suites (`shutdown_lifecycle_tests`,
  `cvar_adapter_tests`, `pair_tests` against the real 6965/6915 binaries),
  6962 predecessor mutant rejection, and the static-CRT/export/18-symbol Tier0
  import audit pass.

- `unlocker-build-6962.patch` (apply after 6961): adds the exact reviewed 6962
  server (`cf9e8cf4...`) paired with the unchanged reviewed
  6938/6940/6942/6947/6950/6953/6954/6956/6957/6959/6960/6961 Tier0 binary (`f5567818...`) and
  its relocated Config001 secondary table and methods (`0x2d1ec10`; slots
  `0xa94e84`/`0xa94e90`/`0xa90100`, all three complete method bodies
  `0xa8acb0`/`0xa8ad30`/`0xa90100` masked-equal to 6915). The Tier0 `CCvar`
  table (`0x313208`), all 14 adapter slots (`cvar_slots_6938.inc`), and
  `DollySafeGetConVarData` slot-43 bounds checking remain unchanged. Earlier
  accepted pairs, secure-mode rejection, and owned-command shutdown behavior
  remain intact. Three compiled CTest suites (`shutdown_lifecycle_tests`,
  `cvar_adapter_tests`, `pair_tests` against the real 6962/6915 binaries),
  6961 predecessor mutant rejection, and the static-CRT/export/18-symbol Tier0
  import audit pass.

- `unlocker-build-6961.patch` (apply after 6960): adds the exact reviewed 6961
  server (`3f267357...`) paired with the unchanged reviewed
  6938/6940/6942/6947/6950/6953/6954/6956/6957/6959/6960 Tier0 binary (`f5567818...`) and
  its relocated Config001 secondary table and methods (`0x2d1ebf0`; slots
  `0xa94ee4`/`0xa94ef0`/`0xa90160`, all three complete method bodies
  `0xa8ad10`/`0xa8ad90`/`0xa90160` masked-equal to 6915). The Tier0 `CCvar`
  table (`0x313208`), all 14 adapter slots (`cvar_slots_6938.inc`), and
  `DollySafeGetConVarData` slot-43 bounds checking remain unchanged. Earlier
  accepted pairs, secure-mode rejection, and owned-command shutdown behavior
  remain intact. Three compiled CTest suites (`shutdown_lifecycle_tests`,
  `cvar_adapter_tests`, `pair_tests` against the real 6961/6915 binaries),
  6960 predecessor mutant rejection, and the static-CRT/export/18-symbol Tier0
  import audit pass.

- `unlocker-build-6960.patch` (apply after 6959): adds the exact reviewed 6960
  server (`501ae26f...`) paired with the unchanged reviewed
  6938/6940/6942/6947/6950/6953/6954/6956/6957/6959 Tier0 binary (`f5567818...`) and
  its relocated Config001 secondary table and methods (`0x2d1ec10`; slots
  `0xa94c34`/`0xa94c40`/`0xa8feb0`, all three complete method bodies
  `0xa8aa60`/`0xa8aae0`/`0xa8feb0` masked-equal to 6915). The Tier0 `CCvar`
  table (`0x313208`), all 14 adapter slots (`cvar_slots_6938.inc`), and
  `DollySafeGetConVarData` slot-43 bounds checking remain unchanged. Earlier
  accepted pairs, secure-mode rejection, and owned-command shutdown behavior
  remain intact. Three compiled CTest suites (`shutdown_lifecycle_tests`,
  `cvar_adapter_tests`, `pair_tests` against the real 6960/6915 binaries),
  6959 predecessor mutant rejection, and the static-CRT/export/18-symbol Tier0
  import audit pass.

- `unlocker-build-6959.patch` (apply after 6954): adds the exact reviewed 6959
  server (`08a7f8b3...`) paired with the unchanged reviewed
  6938/6940/6942/6947/6950/6953/6954/6956/6957 Tier0 binary (`f5567818...`) and
  its relocated Config001 secondary table and methods (`0x2d1ab68`; slots
  `0xa93d34`/`0xa93d40`/`0xa8f3d0`, all three complete method bodies
  `0xa89f80`/`0xa8a000`/`0xa8f3d0` masked-equal to 6915). The Tier0 `CCvar`
  table (`0x313208`), all 14 adapter slots (`cvar_slots_6938.inc`), and
  `DollySafeGetConVarData` slot-43 bounds checking remain unchanged. Earlier
  accepted pairs, secure-mode rejection, and owned-command shutdown behavior
  remain intact. Three compiled CTest suites (`shutdown_lifecycle_tests`,
  `cvar_adapter_tests`, `pair_tests` against the real 6959/6915 binaries),
  6954 predecessor mutant rejection, and the static-CRT/export/18-symbol Tier0
  import audit pass.

- `unlocker-build-6954.patch` (apply after 6953): adds the exact reviewed 6954
  server (`6430c0a7...`) paired with the unchanged reviewed 6938/6940/6942/6947/6950/6953
  Tier0 binary (`f5567818...`) and its relocated Config001 secondary table and
  methods (`0x2d19bb8`; slots `0xa93764`/`0xa93770`/`0xa8ee00`, all three
  complete method bodies `0xa899b0`/`0xa89a30`/`0xa8ee00` masked-equal to
  6915). The Tier0 `CCvar` table (`0x313208`), all 14 adapter slots
  (`cvar_slots_6938.inc`), and `DollySafeGetConVarData` slot-43 bounds checking
  remain unchanged from 6938/6940/6942/6947/6950/6953. Earlier accepted pairs, secure-mode
  rejection, and owned-command shutdown behavior remain intact. Three compiled
  CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`, `pair_tests`
  against the real 6954/6915 binaries), 6953 predecessor mutant rejection, and
  the static-CRT/export/18-symbol Tier0 import audit pass.

- `unlocker-build-6953.patch` (apply after 6950): adds the exact reviewed 6953
  server (`d9535e4a...`) paired with the unchanged reviewed 6938/6940/6942/6947/6950
  Tier0 binary (`f5567818...`) and its relocated Config001 secondary table and
  methods (`0x2d19b28`; slots `0xa937a4`/`0xa937b0`/`0xa8ee40`, all three
  complete method bodies `0xa899f0`/`0xa89a70`/`0xa8ee40` masked-equal to
  6915). The Tier0 `CCvar` table (`0x313208`), all 14 adapter slots
  (`cvar_slots_6938.inc`), and `DollySafeGetConVarData` slot-43 bounds checking
  remain unchanged from 6938/6940/6942/6947/6950. Earlier accepted pairs, secure-mode
  rejection, and owned-command shutdown behavior remain intact. Three compiled
  CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`, `pair_tests`
  against the real 6953/6915 binaries), 6950 predecessor mutant rejection, and
  the static-CRT/export/18-symbol Tier0 import audit pass.

- `unlocker-build-6950.patch` (apply after 6947): adds the exact reviewed 6950
  server (`1853e339...`) paired with the unchanged reviewed 6938/6940/6942/6947
  Tier0 binary (`f5567818...`) and its relocated Config001 secondary table and
  methods (`0x2d18b08`; slots `0xa92e24`/`0xa92e30`/`0xa8e4c0`, all three
  complete method bodies `0xa89070`/`0xa890f0`/`0xa8e4c0` masked-equal to
  6915). The Tier0 `CCvar` table (`0x313208`), all 14 adapter slots
  (`cvar_slots_6938.inc`), and `DollySafeGetConVarData` slot-43 bounds checking
  remain unchanged from 6938/6940/6942/6947. Earlier accepted pairs, secure-mode
  rejection, and owned-command shutdown behavior remain intact. Three compiled
  CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`, `pair_tests`
  against the real 6950/6915 binaries), 6947 predecessor mutant rejection, and
  the static-CRT/export/18-symbol Tier0 import audit pass.

- `unlocker-build-6947.patch` (apply after 6942): adds the exact reviewed 6947
  server (`70984c5e...`) paired with the unchanged reviewed 6938/6940/6942 Tier0
  binary (`f5567818...`) and its relocated Config001 secondary table and
  methods (`0x2d15248`; slots `0xa91324`/`0xa91330`/`0xa8c9c0`, all three
  complete method bodies `0xa87570`/`0xa875f0`/`0xa8c9c0` masked-equal to
  6915). The Tier0 `CCvar` table (`0x313208`), all 14 adapter slots
  (`cvar_slots_6938.inc`), and `DollySafeGetConVarData` slot-43 bounds checking
  remain unchanged from 6938/6940/6942. Earlier accepted pairs, secure-mode
  rejection, and owned-command shutdown behavior remain intact. Three compiled
  CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`, `pair_tests`
  against the real 6947/6915 binaries), 6942 predecessor mutant rejection, and
  the static-CRT/export/18-symbol Tier0 import audit pass.

- `unlocker-build-6942.patch` (apply after 6940): adds the exact reviewed 6942
  server (`c8f5dd38...`) paired with the unchanged reviewed 6938/6940 Tier0
  binary (`f5567818...`) and its relocated Config001 secondary table and
  methods (`0x2d15288`; slots `0xa911b4`/`0xa911c0`/`0xa8c850`, all three
  complete method bodies `0xa87400`/`0xa87480`/`0xa8c850` masked-equal to
  6915). The Tier0 `CCvar` table (`0x313208`), all 14 adapter slots
  (`cvar_slots_6938.inc`), and `DollySafeGetConVarData` slot-43 bounds checking
  remain unchanged from 6938/6940. Earlier accepted pairs, secure-mode
  rejection, and owned-command shutdown behavior remain intact. Three compiled
  CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`, `pair_tests`
  against the real 6942/6915 binaries), 6940 predecessor mutant rejection, and
  the static-CRT/export/18-symbol Tier0 import audit pass.

- `unlocker-build-6940.patch` (apply after 6938): adds the exact reviewed 6940
  server (`5d996fe0...`) paired with the unchanged reviewed 6938 Tier0 binary
  (`f5567818...`) and its relocated Config001 secondary table and methods
  (`0x2d152a8`; slots `0xa91184`/`0xa91190`/`0xa8c820`, all three complete
  method bodies `0xa873d0`/`0xa87450`/`0xa8c820` masked-equal to 6915). The
  Tier0 `CCvar` table (`0x313208`), all 14 adapter slots (`cvar_slots_6938.inc`),
  and `DollySafeGetConVarData` slot-43 bounds checking remain unchanged from
  6938. Earlier accepted pairs, secure-mode rejection, and owned-command
  shutdown behavior remain intact. Three compiled CTest suites
  (`shutdown_lifecycle_tests`, `cvar_adapter_tests`, `pair_tests` against the
  real 6940/6915 binaries), 6938 predecessor mutant rejection, and the
  static-CRT/export/18-symbol Tier0 import audit pass.

- `unlocker-build-6938.patch` (apply after 6915, with `cvar_slots_6938.inc`):
  adds the exact reviewed 6938 server (`fe5914a7...`) paired with the new
  reviewed 6938 Tier0 binary (`f5567818...`) and its relocated Config001
  secondary table and methods (`0x2d15298`; slots `0xa91064`/`0xa91070`/`0xa8c700`,
  all three complete method bodies `0xa872b0`/`0xa87330`/`0xa8c700` masked-equal
  to 6915). The new Tier0 retains `CCvar` vtable `0x313208` and shifts all 14
  adapter slots uniformly by `+0x20` (`cvar_slots_6938.inc`, all 14 bodies
  masked-equal/leaf-equal to 6897-6915); `CCvar::GetConVarData` (slot 41,
  `0x6c670`, 191 bytes masked-equal) retains the `+0x48`/`+0x4a`/`+0x50` 16-byte
  `CUtlLinkedList` layout so `DollySafeGetConVarData` slot-43 bounds checking
  is enabled for build 6938 as well. Earlier accepted pairs, secure-mode
  rejection, and owned-command shutdown behavior remain intact. Three compiled
  CTest suites (`shutdown_lifecycle_tests`, `cvar_adapter_tests`, `pair_tests`
  against the real 6938/6915 binaries), 6915 predecessor mutant rejection, and
  the static-CRT/export/18-symbol Tier0 import audit pass.

- `unlocker-build-6915.patch` (apply after 6912): adds the exact reviewed 6915
  server paired with the unchanged reviewed 6897/6899/6905/6909/6911/6912 Tier0 binary
  and its relocated Config001 secondary table and methods (`0x2be8be0`; slots
  `0x9c3c44`/`0x9c3c50`/`0x9c8580`, all three complete method bodies
  `0x9c46c0`/`0x9c4740`/`0x9c8580` masked-equal to 6912/6913). The Tier0 CCvar table
  (`0x313208`), all fourteen adapter slots (`cvar_slots_6864.inc`), and
  `DollySafeGetConVarData` slot-43 bounds checking remain unchanged from 6912.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1424
  actual-function pair checks, predecessor mutant rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6912.patch` (apply after 6911): adds the exact reviewed 6912
  server paired with the unchanged reviewed 6897/6899/6905/6909/6911 Tier0 binary. The 6912
  `server.dll` code, data, exception and relocation sections are byte-identical to 6911 (only
  seven debug-directory/PDB identity bytes and the PE timestamp changed), so the Config001 table
  and methods are unchanged (`0x2be7b20`; slots `0x9c3134`/`0x9c3140`/`0x9c7a70`), proven by
  RTTI/vtable/method verification against the retained 6911 review. The Tier0 CCvar table
  (`0x313208`) and all fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6911.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Also wraps `ICvar` slot 43 (`GetConVarData`) with
  `DollySafeGetConVarData`, bounds-checking against the reviewed `tier6897`
  `CCvar` `CUtlLinkedList` (`+0x48` total elements, `+0x4a` capacity, `+0x50`
  16-byte nodes), skipping freed slots cleanly, and rejecting non-pointer
  sentinels (`0xffffffff` / `< 0x10000`) so `cvar_unhide` cannot read past the
  end of the ConVar table and crash during hideout startup. Three compiled
  ABI/lifecycle suites, 1415 actual-function pair checks, the 6911 predecessor
  rejection and the static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6911.patch` (apply after 6909): adds the exact reviewed 6911
  server paired with the unchanged reviewed 6897/6899/6905/6909 Tier0 binary. The 6911
  `server.dll` code, data, exception and relocation sections are byte-identical to 6909, so the
  Config001 table and methods are unchanged (`0x2be7b20`; slots `0x9c3134`/`0x9c3140`/`0x9c7a70`),
  proven by RTTI/vtable/method verification against the retained 6909 review. The Tier0 CCvar
  table (`0x313208`) and all fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6909.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1406
  actual-function pair checks, the 6909 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6909.patch` (apply after 6905): adds the exact reviewed 6909
  server paired with the unchanged reviewed 6897/6899/6905 Tier0 binary and its relocated
  Config001 table and methods (`0x2be7b20`; slots `0x9c3134`/`0x9c3140`/`0x9c7a70`), proven by
  vtable/method verification against the retained 6905 review. The Tier0 CCvar
  table (`0x313208`) and all fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6905.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1397
  actual-function pair checks, the 6905 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6905.patch` (apply after 6899): adds the exact reviewed 6905
  server paired with the unchanged reviewed 6897/6899 Tier0 binary and its relocated
  Config001 table and methods (`0x2be7b70`; slots `0x9c3174`/`0x9c3180`/`0x9c7ab0`), proven by masked
  whole-unwind-family comparison of all three bodies against the retained 6897 review. The Tier0 CCvar
  table (`0x313208`) and all fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6899.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1388
  actual-function pair checks, the 6899 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6899.patch` (apply after 6897): adds the exact reviewed 6899
  server paired with the unchanged reviewed 6897/6899 Tier0 binary and its relocated
  Config001 table and methods (`0x2bc5d78`; slots `0x9bed34`/`0x9bed40`/`0x9c2f70`), proven by masked
  whole-unwind-family comparison of all three bodies against the retained 6897 review. The Tier0 binary,
  CCvar table (`0x313208`) and all fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6897.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1380
  actual-function pair checks, the 6897 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6897.patch` (apply after 6895): adds the exact reviewed 6897
  server paired with the reviewed 6897 Tier0 binary and its relocated
  Config001 table and methods (`0x2bc46e8`; slots `0x9bd584`/`0x9bd590`/`0x9c17c0`), proven by masked
  whole-unwind-family comparison of all three bodies against the retained 6895 review. The Tier0 CCvar
  table (`0x313208`) and all fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6895.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1371
  actual-function pair checks, the 6895 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6895.patch` (apply after 6894): adds the exact reviewed 6895
  server paired with the unchanged 6866/6871/6872/6873/6875/6877/6880/6882/6883/6889/6890/6891/6894 Tier0 binary and its relocated
  Config001 table and methods (`0x2bc5740`; slots `0x9c05b4`/`0x9c05c0`/`0x9c3ee0`), proven by masked
  whole-unwind-family comparison of all three bodies against the retained 6894 review. The Tier0 CCvar
  table and the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6894.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1361
  actual-function pair checks, the 6894 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6894.patch` (apply after 6891): adds the exact reviewed 6894
  server paired with the unchanged 6866/6871/6872/6873/6875/6877/6880/6882/6883/6889/6890/6891 Tier0 binary and its relocated
  Config001 table and methods (`0x2bc46c0`; slots `0x9bf4d4`/`0x9bf4e0`/`0x9c2e00`), proven by masked
  whole-unwind-family comparison of all three bodies against the retained 6891 review. The Tier0 CCvar
  table and the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6891.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1351
  actual-function pair checks, the 6891 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6891.patch` (apply after 6890): adds the exact reviewed 6891
  server paired with the unchanged 6866/6871/6872/6873/6875/6877/6880/6882/6883/6889/6890 Tier0 binary and its relocated
  Config001 table and methods (`0x2bc41d8`; slots `0x9bf514`/`0x9bf584`/`0x9c2e90`), proven by masked
  whole-unwind-family comparison of all three bodies against the retained 6890 review. The Tier0 CCvar
  table and the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6890.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1341
  actual-function pair checks, the 6890 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6890.patch` (apply after 6889): adds the exact reviewed 6890
  server paired with the unchanged 6866/6871/6872/6873/6875/6877/6880/6882/6883/6889 Tier0 binary and its relocated
  Config001 table and methods (`0x2bc6168`; slots `0x9c0cc0`/`0x9c0cd4`/`0x9c2da0`), proven by masked
  whole-unwind-family comparison of all three bodies against the 6883 review. The Tier0 CCvar
  table and the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6889.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1331
  actual-function pair checks, the 6889 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6889.patch` (apply after 6883): adds the exact reviewed 6889
  server paired with the unchanged 6866/6871/6873/6875/6877/6880/6882/6883 Tier0 binary and its relocated
  Config001 table and methods (`0x2bca9d8`; slots `0x9c3324`/`0x9c3330`/`0x9c3c70`), proven by masked
  whole-unwind-family comparison of all three bodies against the 6883 review. The Tier0 CCvar
  table and the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866-6883.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1321
  actual-function pair checks, the 6883 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6883.patch` (apply after 6882): adds the exact reviewed 6883
  server paired with the unchanged 6866/6871/6873/6875/6877/6880/6882 Tier0 binary. The reviewed
  Config001 table and methods are unchanged from 6882 (`0x2bc6570`; slots `0x9c0f80`/`0x9c0f8c`/`0x9c2e30`),
  proven by masked whole-unwind-family comparison of all three bodies against the
  6883 bytes. The Tier0 CCvar table and the fourteen adapter slots
  (`cvar_slots_6864.inc`) are unchanged from 6866/6871/6873/6875/6877/6880/6882.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1311
  actual-function pair checks, the 6882 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6882.patch` (apply after 6880): adds the exact reviewed 6882
  server paired with the unchanged 6866/6871/6873/6875/6877/6880 Tier0 binary and its relocated Config001
  table and methods (`0x2bc6570`; slots `0x9c0f80`/`0x9c0f8c`/`0x9c2e30`). The Tier0 CCvar table and
  the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866/6871/6873/6875/6877/6880.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1301
  actual-function pair checks, the 6880 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6880.patch` (apply after 6877): adds the exact reviewed 6880
  server paired with the unchanged 6866/6871/6873/6875/6877 Tier0 binary and its relocated Config001
  table and methods (`0x2bc6570`; slots `0x9c1180`/`0x9c118c`/`0x9c3030`). The Tier0 CCvar table and
  the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866/6871/6873/6875/6877.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1291
  actual-function pair checks, the 6877 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6877.patch` (apply after 6875): adds the exact reviewed 6877
  server paired with the unchanged 6866/6871/6873/6875 Tier0 binary and its relocated Config001
  table and methods (`0x2bc6580`; slots `0x9c0ad8`/`0x9c0ae4`/`0x9c2c40`). The Tier0 CCvar table and
  the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866/6871/6873/6875.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1281
  actual-function pair checks, the 6875 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6875.patch` (apply after 6873): adds the exact reviewed 6875
  server paired with the unchanged 6866/6871/6873 Tier0 binary and its relocated Config001
  table and methods (`0x2bc6560`; slots `0x9c0458`/`0x9c0464`/`0x9c25c0`). The Tier0 CCvar table and
  the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866/6871/6873.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1271
  actual-function pair checks, the 6873 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6873.patch` (apply after 6872): adds the exact reviewed 6873
  server paired with the unchanged 6866/6871/6872 Tier0 binary and its relocated Config001
  table and methods (`0x2bc6570`; slots `0x9c0318`/`0x9c0324`/`0x9c2480`). The Tier0 CCvar table and
  the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866/6871/6872.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1261
  actual-function pair checks, the 6872 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6872.patch` (apply after 6871): adds the exact reviewed 6872
  server paired with the unchanged 6866/6871 Tier0 binary and its relocated Config001
  table and methods (`0x2bc65a0`; slots `0x9c02b8`/`0x9c02c4`/`0x9c2420`). The Tier0 CCvar table and
  the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866/6871.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1251
  actual-function pair checks, the 6871 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6871.patch` (apply after 6866): adds the exact reviewed 6871
  server paired with the unchanged 6866 Tier0 binary and its relocated Config001
  table and methods (`0x2bc65b0`; slots `0x9c0268`/`0x9c0274`/`0x9c23d0`). The Tier0 CCvar table and
  the fourteen adapter slots (`cvar_slots_6864.inc`) are unchanged from 6866.
  Earlier accepted pairs, secure-mode rejection and owned-command shutdown
  behavior remain intact. Three compiled ABI/lifecycle suites, 1241
  actual-function pair checks, the 6866 predecessor rejection and the
  static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6866.patch` (apply after 6865): adds the exact reviewed 6866
  server/Tier0 pair and its relocated Config001 table and methods
  (`0x2ba0858`; slots `0x9aed9c`/`0x9aeda8`/`0x9b46e0`). The Tier0 CCvar table and the fourteen
  adapter slots kept their RVAs (`cvar_slots_6864.inc`). Earlier accepted pairs,
  secure-mode rejection and owned-command shutdown behavior remain intact. Three
  compiled ABI/lifecycle suites, 1231 actual-function pair checks, the 6865
  predecessor rejection and the static-CRT/export/Tier0 import audit pass.

- `unlocker-build-6865.patch` (apply after 6864): adds the exact reviewed 6865
  server paired with the unchanged 6864 Tier0 binary and its relocated Config001
  table and methods (`0x2b9f178`; slots `0x9abdc4`/`0x9abdd0`/`0x9b18b0`). The
  fourteen adapter slots (`cvar_slots_6864.inc`), earlier accepted pairs,
  secure-mode rejection and owned-command shutdown behavior remain intact. Three
  compiled ABI/lifecycle suites, 1221 actual-function pair checks, the 6864
  predecessor rejection and the static-CRT/export/Tier0 import audit pass. This
  is offline proof; live build 6865 acceptance is pending.

- `unlocker-build-6864.patch` (apply after6861), with `cvar_slots_6864.inc`:
  adds the exact reviewed 6864 server/Tier0 pair and its relocated Config001
  table and methods. The fourteen adapter methods kept their RVAs. Earlier
  accepted pairs, secure-mode rejection and owned-command shutdown behavior
  remain intact. Three compiled ABI/lifecycle suites, 1212 actual-function pair
  checks, the 6861 predecessor rejection and the static-CRT/export/Tier0 import
  audit pass. Bounded build6864 startup, seeking, camera/path and short
  Color/Depth/Players export sessions also pass; this does not claim exhaustive
  runtime or driver qualification.

- `unlocker-build-6861.patch` (apply after6860), with `cvar_slots_6861.inc`:
  adds the exact reviewed server/Tier0 pair and relocated Config001 methods.
  Fourteen adapter methods were independently reviewed. Existing accepted pairs,
  secure-mode rejection and owned-command shutdown behavior remain intact.
  Three compiled ABI/lifecycle suites,1203 actual-function pair checks, the
  predecessor rejection, static-CRT/export/Tier0 import audit pass. Bounded
  build6861 startup, seeking, camera/path and short Color/Depth/Players export
  sessions also pass. The historical Steam networking shutdown assertion remains
  visible; this does not claim exhaustive runtime or driver qualification.

- `unlocker-build-6806.patch` (apply after6805): local identifier
  `v0.5.2-dolly-build-6806`, retaining upstream v0.5.2 and pinned source/SDK
  provenance. Adds only the reviewed server6806/Tier0 exact pair; the named
  Source2ServerConfig001 secondary+8 table and Connect/Disconnect/GetTickInterval
  ABI remain reviewed, with all earlier pairs and shutdown guards retained.
  Three compiled ABI/lifecycle tests and512 actual gate/table checks pass; the
  current-public predecessor refuses the new pair. The static-CRT candidate
  retains its two interface exports and imports only available Tier0 symbols.
  This is offline proof; no6806 live startup/export/shutdown acceptance is claimed.
  Dolly's existing isolated Early Development warning bool remains specific to
  that stock notice; it does not skip hero announcements or weaken startup gates.

The bundled `bin/win64/server.dll` is a locally built modification of
[cvar-unhide-s2-citadel v0.5.2](https://github.com/Artemon121/cvar-unhide-s2-citadel),
which is MIT licensed (see `LICENSE.md`). The upstream project is not
affiliated with Deadlock Dolly and does not endorse this build.

## Why

The upstream plugin registers two of its own console commands during
`Connect` but never removes them on `Disconnect`. During process teardown, the
game's command registry can then reach a command object whose SDK reference was
already invalidated, producing an access violation on normal game exit.

## Changes

- `unlocker-build-6785.patch` (apply after the 6782 patch): adds the reviewed
  build6785 server and its configuration interface. Builds6782 and6785 use
  the same tier0 binary, so both exact server pairs remain supported. Unknown
  and crossed pairs are refused. Existing secure-mode and shutdown code is
  unchanged. Offline checks passed; live acceptance is recorded separately.

- `unlocker-build-6753.patch` (apply after the 6746 patch): adds the exact
  October5 server hash; the reviewed Source2ServerConfig001 secondary table
  moved +0x4240 while all three method bodies and the this-8 thunks are
  unchanged from 6746. Unknown module identities remain refused. Import,
  offline ABI and lifecycle checks pass; build6753 live acceptance pending.

- `unlocker-build-6746.patch` (apply after the 6745 patch): adds the exact
  October4 server hash; the reviewed Source2ServerConfig001 secondary table
  moved +0x1000 while all three method bodies and the this-8 thunks are
  unchanged from 6745. Unknown module identities remain refused. Import,
  offline ABI and lifecycle checks pass; build6746 live acceptance pending.

- `unlocker-build-6745.patch` (apply after the 6742 patch): adds the exact
  October2 hotfix server hash; the reviewed Source2ServerConfig001 vtable and
  all three method bodies are pure relocations of 6742 (slots +0x70). Connect
  and Disconnect keep the this-8 thunk ABI and the tick method still returns a
  float. Unknown module identities remain refused. Import, offline ABI and
  lifecycle checks pass; build6745 live acceptance pending.

- `unlocker-build-6742.patch` (apply after the 6739 patch): adds the exact
  October2 hotfix server hash; the reviewed Source2ServerConfig001 vtable and
  all three method bodies are unchanged from 6739. Connect/Disconnect keep the
  this-8 thunk ABI and the tick method still returns a float. Unknown module
  identities remain refused. Import, offline ABI and lifecycle checks pass;
  build6742 live acceptance pending.

- `unlocker-build-6739.patch` (apply after the 6731 patch): adds the exact
  October2 server hash and its relocated Source2ServerConfig001 vtable and
  methods (all three reviewed method bodies relocate byte-identically).
  Connect/Disconnect keep the this-8 thunk ABI and the tick method still
  returns a float. Unknown module identities remain refused. Import, offline
  ABI and lifecycle checks pass; build6739 live acceptance pending.

- `unlocker-build-6731.patch` (apply after the 6728 patch): adds the exact
  October1 server hash and its relocated Source2ServerConfig001 vtable and
  methods. Connect/Disconnect keep the this-8 thunk ABI and the tick method
  still returns a float. Unknown module identities remain refused. Import,
  offline ABI and lifecycle checks pass; build6731 live acceptance pending.

- `unlocker-build-6730.patch` (apply after the 6728 patch): adds the exact
  October1 server hash and its relocated Source2ServerConfig001 vtable and
  methods. Connect/Disconnect keep the this-8 thunk ABI and the tick method
  still returns a float. Unknown module identities remain refused. Import,
  offline ABI and lifecycle checks pass; build6730 live acceptance pending.

- `unlocker-build-6728.patch` (apply after the 6726 patch): adds the exact
  October1 server hash and its relocated Source2ServerConfig001 vtable and
  methods. Connect/Disconnect keep the this-8 thunk ABI and the tick method
  still returns a float. Unknown module identities remain refused. Import,
  offline ABI and lifecycle checks pass; build6728 live acceptance pending.

- `unlocker-build-6723.patch` (apply after the 6722 patch): adds the exact
  September30 server hash and reviewed secondary configuration interface.
  Connect/Disconnect retain their this-8 thunk ABI and the tick method still
  returns a float. Unknown module identities remain refused. The current
  tier0 imports, offline ABI and lifecycle tests pass; build6723 live startup
  and replay/shutdown acceptance are pending.

- `unlocker-build-6722.patch` (apply after the 6712 patch): retain the exact
  ICvar adapter and add the reviewed hotfix server hash/config vtable tuple.
  Version6722 preserves the Connect/Disconnect this-8 thunk ABI and float tick
  interval method. Unknown server hashes still refuse before registration.
  Dolly also checks the editing profile's server fingerprint before mounting,
  so a future server-only update produces a launcher error before game startup.

- `unlocker-shutdown.patch` (upstream commit
  `505547d58e4b66001406a8fa618548364f7cdb4d`): track a successful `Connect`,
  avoid registering after a failed one, hook the server-config `Disconnect` to
  unregister the two commands owned by this exact source while `ICvar` is still
  connected, invalidate those same objects, and pair `ConVar_Unregister` and
  `DisconnectInterfaces` with startup.
- `sdk-disconnect.patch` (alliedmodders `hl2sdk` commit
  `7ae489c1722dfb117ff080d6403d85e01e9c53c9`): `DisconnectInterfaces` clears
  the pointed-to interface storage instead of overwriting its own bookkeeping
  pointer.

- `unlocker-build-6712.patch` (apply after the source shutdown patch): adapt the
  pinned SDK to Deadlock build 6712's changed ICvar layout. Only the unlocker
  DLL's own interface pointers use the adapter; the engine's ICvar object and
  vtable remain intact. Exact tier0 and server hashes, the server-config vtable,
  and the used ICvar target addresses must match before registration. The
  existing reviewed legacy tier0 builds retain their original SDK path.
- The same patch removes a mandatory import of the deleted optional
  `g_bUpdateStringTokenDatabase` export. Legacy builds resolve their original
  flag by name; the reviewed new build disables that optional debug database
  tracking. Token hashing and cvar definitions are unchanged.
- Preserve the owned-command shutdown fix and secure-mode rejection; reject
  unknown layouts, clean up after adapter failure, avoid hooking repeated
  requests for the same server-config object, and protect the exact vtable
  slot address when installing the existing config hooks.

The plugin retains the same cvar unhiding operation. Camera and rendering
behavior are unchanged. Static layout facts are deliberately tied to the
reviewed module hashes; they are not a general compatibility fallback.

## Build

Built from the patched sources with MSVC 19.38.33134.0, x64 Release, static
CRT, C++20, with MASM for the adapter tail transfers, against the pinned SDK
commit above. The result is pinned by
SHA-256 in `THIRD_PARTY.json` and verified by the launcher and native bridge
before use. The unmodified upstream release binary hash is recorded there for
provenance.

Apply `unlocker-shutdown.patch` to the pinned upstream source and
`sdk-disconnect.patch` to its pinned SDK first, then apply the build patches
in the order listed in `THIRD_PARTY.json`, through `unlocker-build-6785.patch`.
The 6712 patch includes `CMakeLists.txt`
and offline tests. With the SDK at `sdk/`:

```text
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel 1
ctest --test-dir build -C Release --output-on-failure
```

The resulting `build/Release/unlocker_shutdown_candidate.dll` is bundled as
`bin/win64/server.dll`. Compiler/linker output is validated before the manifest
and launcher/native hash pins are updated; never change pins to accept an
unreviewed binary.

Offline build, actual assembled adapter ABI tests, synthetic shutdown/lifecycle
tests and an installed-file PE import/export audit passed for this candidate.
Build 6712 startup, command registration and game shutdown remain pending a
bounded Dolly-owned replay test. No live compatibility claim follows from the
offline results.

## License

The upstream MIT license and copyright notice are preserved in `LICENSE.md`.

- `unlocker-build-6726.patch` follows6723. Adds the exact6726 tier0/server pair and secondary interface tuple. Unknown or mixed6726 pairs fail closed; existing reviewed builds retain their paths.

## Build 6801 complete shim and qualification

The current MIT-licensed compatibility shim is included as `build_compat.cpp`.
Its exact source SHA-256 is
`21c9faa03b7c992763fb139aa423fc5a6867d47d1b1d19313637ba57ed85fbdd`.
This is plugin source, not a Valve game binary. It adds the independently
reviewed 6801 tier0/server pair and configuration-interface tuple while
preserving earlier guards, the ICvar adapter and owned-command teardown.

For source reconstruction, use the upstream and SDK commits pinned above,
retain `unlocker-shutdown.patch`, `sdk-disconnect.patch` and the existing build
patches through 6793 for the supporting adapter/CMake sources, then replace
their `build_compat.cpp` with this complete file. Keep all historical patches,
including `unlocker-build-6796.patch` and `unlocker-build-6801.patch`, as change
records. The 6796 file describes a hash substitution rather than a standard
replayable unified hunk; the complete shim avoids requiring that old step.
Do not apply the 6796/6801 incremental changes again after copying the complete
shim. Verify the source hash above before building.

The qualified build used MSVC 19.38.33134.0, toolset v143 14.38.33130,
Windows SDK 10.0.22621.0, MASM, C++20 and the static CRT, against SDK commit
`7ae489c1722dfb117ff080d6403d85e01e9c53c9`. With the patched SDK at `sdk/`,
the established CMake build can be selected explicitly:

```text
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -T "v143,version=14.38.33130" -DCMAKE_SYSTEM_VERSION=10.0.22621.0
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
```

Qualification built this exact shim with the retained supporting sources and
patched pinned SDK; a fresh upstream checkout/reconstruction was not repeated
for this update. `shutdown_lifecycle_tests` and `cvar_adapter_tests` passed.
The additional maintainer `pair_tests` harness passed 462 checks using the
actual build/configuration guard functions, including historical and unknown
module pairs, both optional-export states, and corrupted/null configuration
tables. Its `pair_tests_legacy_mutant` control failed the intended new-pair
admission case. These two extra harness targets are qualification fixtures,
not targets supplied by the historical upstream CMake patch.

Offline review also verified the named server configuration class, all three
complete configuration methods and all 14 complete ICvar adapter function
families. The built DLL's PE imports/exports passed: x64, static CRT, both
`CreateInterface` exports, and tier0 imports present in the complete installed
export table. These results do not establish 6801 live startup, replay,
rendering or shutdown behavior; those require a separate bounded Dolly-owned
test. Keep the binary hash and launcher pins tied to the reviewed build.

## Build6805 exact pair

Adds the reviewed6805 server to the existing6801 Tier0 family without changing historical pair/table guards. Config001 named registration, constructor-owned instance, secondary interface and complete lifecycle bodies are qualified separately from camera profiles. Fresh static-CRT build,487 actual-function pair/table checks, three ABI/lifecycle tests and import/export audit pass offline; in-game results are recorded separately.


## Build6807 exact pair

The current complete compatibility source `build_compat.cpp` has SHA-256
`7fbf2c6cfa316e569946c0453ac6ff6cb7179d000d42c3639f44842011099ed1`. Additive `unlocker-build-6807.patch` records the change from the retained6806 shim. All earlier pairs, table guards, adapter/lifecycle sources and upstream v0.5.2/SDK provenance remain. The actual named Config001 secondary+8 table and three tuple entries retain their reviewed values; relocated registration, constructed object, registry and complete consumers were requalified.

One private MSVC/static-CRT build and all three owning ABI/lifecycle/pair tests passed, including537 actual-function pair/table checks and an intended failing exact6806 predecessor control. The actual DLL has306176 bytes and SHA-256 `6175a79b88eb8e76dc8e7d9ca6eda01cc37f24c3a2519f9e170d56b1e429c25f`; both PE exports/imports and current Tier0 import subset passed. The established patched source/SDK method was reused; a fresh upstream reconstruction was not repeated. These are offline facts; no6807 game load or runtime qualification is claimed.

## Build6819 exact pair

Adds the reviewed 6819 server hash while retaining the 6817 Source2ServerConfig001 table and method bodies (table 0x2b5a1b0; Connect/Disconnect/Interval 0x99d9e4/0x99d9f0/0x99ab40). The candidate passed the three ABI/lifecycle tests and 712 actual-function pair/table checks, and the exact6817 predecessor mutant rejected the new pair. The built DLL is 307200 bytes with SHA-256 `a304dc87f22b1a276463a83ceb0410494b288b92d1f0aef7ef9b4b35df1016b2`. Offline only; no6819 live startup/export/shutdown acceptance is claimed.

## Builds 6853 and 6854 (Ranked Beta Season 2)

Adds only the reviewed new Tier0/server pair and its named Config001 table.
All fourteen ICvar adapter slots retain their calling conventions. The stock
callback containers moved within CCvar; the shim continues to use its methods,
without writing those private fields. Earlier exact pairs and SDK pins remain.
Compiled lifecycle, adapter, pair and predecessor-negative checks pass.

Build6858 adds the exact reviewed server fingerprint to the existing6853 Tier0/Config001 layout. Complete Connect/Disconnect/Interval bodies, adjustor thunks, named registration and vtable tuple remain exact. Prior pairs and teardown guards retained; no6858 runtime claim.
