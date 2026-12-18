| time (UTC) run | kernel | orphan1282 | result | KDL reason (serial) | used pages before -> after |
|---|---|---|---|---|---|
| 21:01:05 metal-B-sem-210050 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 15 s; sem: 20 rounds ok  | - | 2059643 -> 2059942 |
| 21:01:20 metal-B-mutex-210105 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 15 s; mutex: 20 rounds ok  | - | 2061041 -> 2061331 |
| 21:02:10 metal-B-pwrite-210120 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 50 s; pwrite: 300 rounds ok, writes 644  | - | 2061916 -> 2067689 |
| 21:02:20 metal-B-mlock-210210 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; mlock: 300 rounds ok  | - | 2067737 -> 2067942 |
| 21:02:30 metal-B-profiler-210220 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; profiler: 10 rounds ok  | - | 2068380 -> 2068376 |
| 21:02:40 metal-B-rawread-210230 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; rawread: 100 rounds ok  | - | 2069321 -> 2069217 |
| 21:02:50 metal-B-leak-210240 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; leak: FAIL  | - | 2069673 -> 2070425 |
| 21:03:00 metal-B-wao-210250 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; round 1: FAIL (first Interrupted system call, second Operation timed out, child status 0) wao: FAIL  | - | 2070860 -> 2070882 |
| 21:03:25 metal-B-dirty-210300 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 25 s; dirty: PASS, 5 rounds  | - | 2071300 -> 2071540 |
| 21:03:40 metal-B-iobusy-210325 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 15 s; iobusy: FAIL (used pages grew)  | - | 2071982 -> 2072562 |
| 21:03:50 metal-B-anon-210340 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; anon: 10 rounds ok  | - | 2073213 -> 2074126 |
| 21:10:35 metal-B-pwrite3k-210350 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 405 s; pwrite: 3000 rounds ok, writes 6438  | - | 2074023 -> 2080666 |
| 21:21:32 metal-L-sem-212117 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 15 s; sem: 20 rounds ok  | - | 2059152 -> 2059545 |
| 21:21:47 metal-L-mutex-212132 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 15 s; mutex: 20 rounds ok  | - | 2060345 -> 2060670 |
| 21:22:37 metal-L-pwrite-212147 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 50 s; pwrite: 300 rounds ok, writes 538  | - | 2061632 -> 2067018 |
| 21:22:47 metal-L-mlock-212237 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; mlock: 300 rounds ok  | - | 2064147 -> 2064310 |
| 21:22:57 metal-L-profiler-212247 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; profiler: 10 rounds ok  | - | 2064862 -> 2064806 |
| 21:23:07 metal-L-rawread-212257 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; rawread: 100 rounds ok  | - | 2065451 -> 2065702 |
| 21:23:17 metal-L-leak-212307 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; leak: FAIL  | - | 2066416 -> 2067208 |
| 21:23:42 metal-L-wao-212317 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 25 s; wao: PASS, 50 rounds  | - | 2067497 -> 2067640 |
| 21:24:12 metal-L-dirty-212342 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 30 s; dirty: PASS, 5 rounds  | - | 2067919 -> 2068280 |
| 21:24:27 metal-L-iobusy-212412 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 15 s; iobusy: FAIL (used pages grew)  | - | 2068908 -> 2069635 |
| 21:24:37 metal-L-anon-212427 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; anon: 10 rounds ok  | - | 2070042 -> 2070901 |
| 21:27:59 metal-L-pwrite3k-212437 | 59fc0b85a5e7697c | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff000000171aa4 | 2071514 |
| 21:58:54 metal-A-sem-215839 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 15 s; sem: 20 rounds ok  | - | 2060338 -> 2060724 |
| 21:59:09 metal-A-mutex-215854 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 15 s; mutex: 20 rounds ok  | - | 2061726 -> 2061925 |
| 22:14:10 metal-A-pwrite-215909 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | no result after 900 s and no KDL: diagnostic interrupt | - | 2063418 |
| 22:14:29 metal-A-pwrite-215909 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | panic KDL | PANIC: unhandled error! FAR=9d29f795e0 ELR=150246ee0e4 ESR=be000411 | 2063418 |
| 22:23:58 metal-A-mlock-222348 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; mlock: 300 rounds ok  | - | 2072318 -> 2072568 |
| 22:24:08 metal-A-profiler-222358 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; profiler: 10 rounds ok  | - | 2073529 -> 2073486 |
| 22:24:18 metal-A-rawread-222408 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; rawread: 100 rounds ok  | - | 2073735 -> 2073670 |
| 22:24:28 metal-A-leak-222418 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; leak: FAIL  | - | 2074321 -> 2075125 |
| 22:24:38 metal-A-leakctl-222428 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; leakctl: FAIL  | - | 2075282 -> 2075968 |
| 22:25:08 metal-A-wao-222438 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 30 s; wao: PASS, 50 rounds  | - | 2076571 -> 2076834 |
| 22:25:38 metal-A-dirty-222508 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 30 s; dirty: PASS, 5 rounds  | - | 2077215 -> 2078238 |
| 22:25:53 metal-A-iobusy-222538 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 15 s; iobusy: FAIL (used pages grew)  | - | 2078494 -> 2083621 |
| 22:26:03 metal-A-anon-222553 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; anon: 10 rounds ok  | - | 2079919 -> 2080728 |
| 22:37:25 metal-M2-pwrite-223642 | 6149e4f90cfc0763 (by arm; no result file) | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff000000171604 | - |
| 23:05:44 metal-M2-pwrite-230454 | 6149e4f90cfc0763 | c47c88d1a1 | finished after 50 s; pwrite: 300 rounds ok, writes 578  | - | 2063465 -> 2060873 |
| 23:06:09 metal-M2-iobusy-230544 | 6149e4f90cfc0763 | c47c88d1a1 | finished after 25 s; iobusy: FAIL (used pages grew)  | - | 2065899 -> 2066812 |
| 23:06:59 metal-M2-fault-230609 | 6149e4f90cfc0763 | c47c88d1a1 | finished after 50 s; faulttrunc1287: 2000 rounds ok  | - | 2067722 -> 2069532 |
| 23:18:08 metal-M3-pwrite-231718 | d1b391efbc75b849 | 165df374d8 | finished after 50 s; pwrite: 300 rounds ok, writes 676  | - | 2065246 -> 2062678 |
| 23:18:58 metal-M3-fault-231808 | d1b391efbc75b849 | 165df374d8 | finished after 50 s; faulttrunc1287: 2000 rounds ok  | - | 2067576 -> 2071099 |
| 23:40:15 metal-M4r-iobusy3k-233947 | 59af3944d5a26b48 | 165df374d8 | panic KDL | PANIC: ASSERT FAILED (../headers/private/kernel/vm/VMCache.h:409): !orphaned \|\| fWiredCount > 0 | 2070850 |
| 23:50:42 metal-M4r-leak-235027 | 59af3944d5a26b48 | 165df374d8 | finished after 15 s; leak: PASS  | - | 2060523 -> 2063113 |
| 00:02:03 metal-B-leak-000148 | 487d70ae5c9994fb | 165df374d8 | finished after 15 s; leak: PASS  | - | 2068542 -> 2070492 |
| 00:02:33 metal-B-wao-000203 | 487d70ae5c9994fb | 165df374d8 | finished after 30 s; wao: PASS, 50 rounds  | - | 2070969 -> 2071538 |
| 00:02:53 metal-B-iobusy-000233 | 487d70ae5c9994fb | 165df374d8 | finished after 20 s; iobusy: FAIL (used pages grew)  | - | 2082203 -> 2073530 |
| 00:03:03 metal-B-anon-000253 | 487d70ae5c9994fb | 165df374d8 | finished after 10 s; anon: 10 rounds ok  | - | 2078709 -> 2079922 |
| 00:14:49 metal-M3r-pwrite-001404 | e2e01cfaddb3575b | 8f7a57ec5f | finished after 45 s; pwrite: 300 rounds ok, writes 578  | - | 2066439 -> 2069041 |
| 00:15:29 metal-M3r-fault-001449 | e2e01cfaddb3575b | 8f7a57ec5f | finished after 40 s; faulttrunc1287: 2000 rounds ok  | - | 2074169 -> 2067897 |
| 00:26:43 metal-T-sem-002635 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 2065577 |
| 00:37:14 metal-T-pwrite-003700 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 2061628 |
| 00:59:58 metal-B-iobusy3k-005833 | 487d70ae5c9994fb | 8f7a57ec5f | finished after 85 s; iobusy: FAIL (used pages grew)  | - | 2068339 -> 2074364 |
| 01:00:18 metal-B-iobusy-005958 | 487d70ae5c9994fb | 8f7a57ec5f | finished after 20 s; iobusy: PASS  | - | 2075066 -> 2075466 |
| 01:02:43 metal-B-iobusy3k-010118 | 487d70ae5c9994fb | 8f7a57ec5f | finished after 85 s; iobusy: FAIL (used pages grew)  | - | 2079306 -> 2080991 |
| 01:04:08 metal-B-iobusy3k-010243 | 487d70ae5c9994fb | 8f7a57ec5f | finished after 85 s; iobusy: PASS  | - | 2081228 -> 2082576 |
