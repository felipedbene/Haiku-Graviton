| time (UTC) run | kernel | orphan1282 | result | KDL reason (serial) | used pages before -> after |
|---|---|---|---|---|---|
| 20:47:20 large-B-anon-204710 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; anon: 10 rounds ok  | - | 72082 -> 72275 |
| 20:47:35 large-B-sem-204720 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 15 s; sem: 20 rounds ok  | - | 72428 -> 72547 |
| 20:47:50 large-B-iobusy-204735 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 15 s; iobusy: PASS  | - | 72707 -> 72778 |
| 20:52:31 large-B-sem-205216 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 15 s; sem: 20 rounds ok  | - | 70942 -> 71118 |
| 20:52:46 large-B-mutex-205231 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 15 s; mutex: 20 rounds ok  | - | 71310 -> 71389 |
| 20:52:59 large-B-pwrite-205246 | 487d70ae5c9994fb (by arm; no result file) | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff0000001716a4 | - |
| 20:54:06 large-B-mlock-205356 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; mlock: 300 rounds ok  | - | 71516 -> 71482 |
| 20:54:16 large-B-profiler-205406 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; profiler: 10 rounds ok  | - | 71493 -> 71453 |
| 20:54:26 large-B-rawread-205416 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; rawread: 100 rounds ok  | - | 71528 -> 71280 |
| 20:54:36 large-B-leak-205426 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; leak: PASS  | - | 71668 -> 71802 |
| 20:54:46 large-B-wao-205436 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; round 1: FAIL (first Interrupted system call, second Operation timed out, child status 0) wao: FAIL  | - | 71957 -> 71957 |
| 20:55:11 large-B-dirty-205446 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 25 s; dirty: PASS, 5 rounds  | - | 72004 -> 72138 |
| 20:55:26 large-B-iobusy-205511 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 15 s; iobusy: PASS  | - | 72048 -> 72104 |
| 20:55:36 large-B-anon-205526 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; anon: 10 rounds ok  | - | 72079 -> 72184 |
| 20:55:49 large-B-pwrite3k-205536 | 487d70ae5c9994fb (by arm; no result file) | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff0000001716a4 | - |
| 20:59:30 large-L-sem-205915 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 15 s; sem: 20 rounds ok  | - | 71804 -> 71900 |
| 20:59:45 large-L-mutex-205930 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 15 s; mutex: 20 rounds ok  | - | 72138 -> 72210 |
| 20:59:58 large-L-pwrite-205945 | 59fc0b85a5e7697c (by arm; no result file) | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff000000171aa4 | - |
| 21:01:05 large-L-mlock-210055 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; mlock: 300 rounds ok  | - | 71177 -> 71280 |
| 21:01:15 large-L-profiler-210105 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; profiler: 10 rounds ok  | - | 71376 -> 71328 |
| 21:01:25 large-L-rawread-210115 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; rawread: 100 rounds ok  | - | 71379 -> 71151 |
| 21:01:35 large-L-leak-210125 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; leak: PASS  | - | 72481 -> 72508 |
| 21:01:45 large-L-wao-210135 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; round 1: FAIL (first Interrupted system call, second Operation timed out, child status 0) wao: FAIL  | - | 72748 -> 72883 |
| 21:02:15 large-L-dirty-210145 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 30 s; dirty: PASS, 5 rounds  | - | 72927 -> 73056 |
| 21:02:30 large-L-iobusy-210215 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 15 s; iobusy: PASS  | - | 72965 -> 73043 |
| 21:02:40 large-L-anon-210230 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s; anon: 10 rounds ok  | - | 73191 -> 73218 |
| 21:08:18 large-L-pwrite3k-210240 | 59fc0b85a5e7697c | pre-c47c88d1a1 | panic KDL | PANIC: VMArea::Unwire(0x105258d8000, 0x9000, 0): no such range | 73220 |
| 21:21:04 large-A-sem-212049 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 15 s; sem: 20 rounds ok  | - | 71648 -> 72019 |
| 21:21:19 large-A-mutex-212104 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 15 s; mutex: 20 rounds ok  | - | 71984 -> 72075 |
| 21:42:18 large-A-pwrite-212119 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | panic KDL | PANIC: unhandled error! FAR=b06fda6008 ELR=ffff0000000889b0 ESR=be000000 | 72289 |
| 21:43:24 large-A-mlock-214314 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; mlock: 300 rounds ok  | - | 74779 -> 74700 |
| 21:43:34 large-A-profiler-214324 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; profiler: 10 rounds ok  | - | 74773 -> 74716 |
| 21:43:44 large-A-rawread-214334 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; rawread: 100 rounds ok  | - | 72080 -> 71844 |
| 21:43:54 large-A-leak-214344 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; WDOG-SIGNAL 11 RC 139 | - | 72138 -> 72171 |
| 21:44:04 large-A-wao-214354 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; WDOG-SIGNAL 11 RC 139 | - | 72300 -> 72304 |
| 21:44:14 large-A-dirty-214404 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; WDOG-SIGNAL 11 RC 139 | - | 72365 -> 72369 |
| 21:44:24 large-A-iobusy-214414 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; WDOG-SIGNAL 11 RC 139 | - | 72363 -> 72366 |
| 21:44:34 large-A-anon-214424 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | finished after 10 s; anon: 10 rounds ok  | - | 72392 -> 72452 |
| 21:50:59 large-M2-pwrite-215004 | 6149e4f90cfc0763 | pre-c47c88d1a1 | finished after 55 s; pwrite: 300 rounds ok, writes 676  | - | 71265 -> 67895 |
| 21:51:14 large-M2-iobusy-215059 | 6149e4f90cfc0763 | pre-c47c88d1a1 | finished after 15 s; iobusy: PASS  | - | 71698 -> 71929 |
| 22:08:31 large-M3-pwrite-215330 | d1b391efbc75b849 | pre-c47c88d1a1 | no result after 900 s and no KDL: diagnostic interrupt | - | 71266 |
| 22:08:50 large-M3-pwrite-215330 | d1b391efbc75b849 | pre-c47c88d1a1 | panic KDL | PANIC: unhandled error! FAR=769a6ea208 ELR=ffff0000000889f0 ESR=be000000 | 71266 |
| 22:10:52 large-M3-iobusy-221037 | d1b391efbc75b849 | pre-c47c88d1a1 | finished after 15 s; iobusy: PASS  | - | 73452 -> 73516 |
| 22:11:18 large-M3-dirty-221052 | d1b391efbc75b849 | pre-c47c88d1a1 | finished after 26 s; dirty: PASS, 5 rounds  | - | 73462 -> 76310 |
| 22:13:49 large-M4-iobusy-221334 | a68a3741d1a9a316 | pre-c47c88d1a1 | finished after 15 s; iobusy: PASS  | - | 71890 -> 72065 |
| 22:13:59 large-M4-leak-221349 | a68a3741d1a9a316 | pre-c47c88d1a1 | finished after 10 s; leak: PASS  | - | 72079 -> 72107 |
| 22:14:14 large-M4-sem-221359 | a68a3741d1a9a316 | pre-c47c88d1a1 | finished after 15 s; sem: 20 rounds ok  | - | 72352 -> 72536 |
| 22:16:39 large-M1-sem-221631 | cf729204f567a2d0 | pre-c47c88d1a1 | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1286): page->WiredCount() == 0 | 71939 |
| 22:18:20 large-M1-mlock-221812 | cf729204f567a2d0 | pre-c47c88d1a1 | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1286): page->WiredCount() == 0 | 72356 |
| 22:20:01 large-M1-leak-221953 | cf729204f567a2d0 | pre-c47c88d1a1 | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1286): page->WiredCount() == 0 | 72321 |
| 22:22:00 large-M1-iobusy-222152 | cf729204f567a2d0 | pre-c47c88d1a1 | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1286): page->WiredCount() == 0 | 71379 |
| 22:26:05 large-B-leak-222555 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; leak: PASS  | - | 71603 -> 71623 |
| 22:26:15 large-B-leakctl-222605 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 10 s; leakctl: PASS  | - | 71782 -> 71713 |
| 22:26:40 large-B-wao-222615 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 25 s; wao: PASS, 50 rounds  | - | 71837 -> 73053 |
| 22:27:05 large-B-iobusy-222640 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 25 s; iobusy: PASS  | - | 72928 -> 73018 |
| 22:28:05 large-B-pwrite-222705 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 60 s; pwrite: 300 rounds ok, writes 770  | - | 73020 -> 73373 |
| 22:35:10 large-B-pwrite3k-222805 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 425 s; pwrite: 3000 rounds ok, writes 6332  | - | 74275 -> 71129 |
| 22:37:42 large-L-leak-223727 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 15 s; leak: FAIL  | - | 73340 -> 72266 |
| 22:37:52 large-L-leakctl-223742 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 10 s;  | - | 72245 -> 72288 |
| 22:38:22 large-L-wao-223752 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 30 s; wao: PASS, 50 rounds  | - | 72416 -> 72658 |
| 22:38:47 large-L-iobusy-223822 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 25 s; iobusy: PASS  | - | 72639 -> 72771 |
| 22:53:49 large-L-pwrite-223847 | 59fc0b85a5e7697c (by arm; no result file) | pre-c47c88d1a1 | panic KDL (#1300, driver was stopped; reboot by hand) | PANIC: VMArea::Unwire(0xc4799d1000, 0x1b000, 0): no such range | - |
| 23:02:28 large-L-pwrite-230143 | 59fc0b85a5e7697c | c47c88d1a1 | finished after 45 s; pwrite: 300 rounds ok, writes 514  | - | 73239 -> 69504 |
| 23:09:28 large-L-pwrite3k-230228 | 59fc0b85a5e7697c | c47c88d1a1 | finished after 420 s; pwrite: 3000 rounds ok, writes 6146  | - | 73547 -> 74279 |
| 23:09:43 large-L-leak-230928 | 59fc0b85a5e7697c | c47c88d1a1 | finished after 15 s; leak: PASS  | - | 74155 -> 74226 |
| 23:34:00 large-L-fault3k-230943 | 59fc0b85a5e7697c | c47c88d1a1 | finished after 1457 s; faulttrunc1287: 3000 rounds ok  | - | 74170 -> 72430 |
| 23:37:12 large-B-leak-233657 | 487d70ae5c9994fb | 165df374d8 | finished after 15 s; leak: PASS  | - | 73765 -> 73822 |
| 23:37:37 large-B-iobusy-233712 | 487d70ae5c9994fb | 165df374d8 | finished after 25 s; iobusy: PASS  | - | 73770 -> 73893 |
| 23:41:22 large-M3r-pwrite-234002 | e2e01cfaddb3575b | 165df374d8 | finished after 80 s; pwrite: 300 rounds ok, writes 918  | - | 73127 -> 69729 |
| 23:47:00 large-M3r-pwrite3k-234122 | e2e01cfaddb3575b | 165df374d8 | panic KDL | PANIC: VMArea::Unwire(0x9dee2a7000, 0x1f000, 0): no such range | 73290 |
| 00:03:37 large-M3r-fault-234836 | e2e01cfaddb3575b | 165df374d8 | no result after 900 s and no KDL: diagnostic interrupt | - | 72136 |
| 00:03:56 large-M3r-fault-234836 | e2e01cfaddb3575b | 165df374d8 | panic KDL | PANIC: unhandled error! FAR=10f8fe49000 ELR=ffff0000000889f0 ESR=be000000 | 72136 |
| 00:09:59 large-M4r-iobusy3k-000931 | 59af3944d5a26b48 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../headers/private/kernel/vm/VMCache.h:409): !orphaned \|\| fWiredCount > 0 | 72973 |
| 00:11:50 large-M4r-leak-001135 | 59af3944d5a26b48 | 8f7a57ec5f | finished after 15 s; leak: PASS  | - | 71155 -> 71345 |
| 00:15:48 large-B-iobusy3k-001417 | 487d70ae5c9994fb | 8f7a57ec5f | finished after 91 s; iobusy: PASS  | - | 73322 -> 73931 |
| 00:18:28 large-A-leak-001813 | 7dad651b5ed4cb3a | 8f7a57ec5f | finished after 15 s; leak: PASS  | - | 72476 -> 72531 |
| 00:18:58 large-A-wao-001828 | 7dad651b5ed4cb3a | 8f7a57ec5f | finished after 30 s; wao: PASS, 50 rounds  | - | 72693 -> 72872 |
| 00:19:18 large-A-iobusy-001858 | 7dad651b5ed4cb3a | 8f7a57ec5f | finished after 20 s; iobusy: FAIL (used pages grew)  | - | 72728 -> 73005 |
| 00:28:31 large-M2-pwrite3k-002142 | 6149e4f90cfc0763 | 8f7a57ec5f | finished after 409 s; pwrite: 3000 rounds ok, writes 6040  | - | 73064 -> 70634 |
| 00:31:04 large-T-sem-003056 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 72249 |
| 00:32:45 large-T-mutex-003237 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 72483 |
| 00:34:26 large-T-mlock-003418 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 75417 |
| 00:37:22 large-T-profiler-003559 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 71875 |
| 00:39:00 large-T-rawread-003852 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 71182 |
| 00:40:57 large-T-leak-004044 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 72121 |
| 00:42:58 large-T-wao-004250 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 71202 |
| 00:45:03 large-T-dirty-004455 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 72879 |
| 00:47:38 large-T-iobusy-004725 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 71686 |
| 00:49:24 large-T-anon-004914 | 94f5c716201a4721 | 8f7a57ec5f | finished after 10 s; anon: 10 rounds ok  | - | 71099 -> 71338 |
| 00:49:32 large-T-pwrite-004924 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 71366 |
| 00:54:07 large-A-iobusy-005342 | 7dad651b5ed4cb3a | 8f7a57ec5f | finished after 25 s; iobusy: PASS  | - | 73526 -> 73657 |
| 00:55:37 large-A-iobusy3k-005407 | 7dad651b5ed4cb3a | 8f7a57ec5f | finished after 90 s; iobusy: PASS  | - | 73711 -> 74512 |
