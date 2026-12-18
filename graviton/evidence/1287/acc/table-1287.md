| time (UTC) run | kernel | orphan1282 | result | KDL reason (serial) | used pages before -> after |
|---|---|---|---|---|---|
| 20:52:59 large-B-pwrite-205246 | 487d70ae5c9994fb (by arm; no result file) | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff0000001716a4 | - |
| 20:55:49 large-B-pwrite3k-205536 | 487d70ae5c9994fb (by arm; no result file) | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff0000001716a4 | - |
| 20:59:58 large-L-pwrite-205945 | 59fc0b85a5e7697c (by arm; no result file) | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff000000171aa4 | - |
| 21:08:18 large-L-pwrite3k-210240 | 59fc0b85a5e7697c | pre-c47c88d1a1 | panic KDL | PANIC: VMArea::Unwire(0x105258d8000, 0x9000, 0): no such range | 73220 |
| 21:42:18 large-A-pwrite-212119 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | panic KDL | PANIC: unhandled error! FAR=b06fda6008 ELR=ffff0000000889b0 ESR=be000000 | 72289 |
| 21:50:59 large-M2-pwrite-215004 | 6149e4f90cfc0763 | pre-c47c88d1a1 | finished after 55 s; pwrite: 300 rounds ok, writes 676  | - | 71265 -> 67895 |
| 22:08:31 large-M3-pwrite-215330 | d1b391efbc75b849 | pre-c47c88d1a1 | no result after 900 s and no KDL: diagnostic interrupt | - | 71266 |
| 22:08:50 large-M3-pwrite-215330 | d1b391efbc75b849 | pre-c47c88d1a1 | panic KDL | PANIC: unhandled error! FAR=769a6ea208 ELR=ffff0000000889f0 ESR=be000000 | 71266 |
| 22:28:05 large-B-pwrite-222705 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 60 s; pwrite: 300 rounds ok, writes 770  | - | 73020 -> 73373 |
| 22:35:10 large-B-pwrite3k-222805 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 425 s; pwrite: 3000 rounds ok, writes 6332  | - | 74275 -> 71129 |
| 22:53:49 large-L-pwrite-223847 | 59fc0b85a5e7697c (by arm; no result file) | pre-c47c88d1a1 | panic KDL (#1300, driver was stopped; reboot by hand) | PANIC: VMArea::Unwire(0xc4799d1000, 0x1b000, 0): no such range | - |
| 23:02:28 large-L-pwrite-230143 | 59fc0b85a5e7697c | c47c88d1a1 | finished after 45 s; pwrite: 300 rounds ok, writes 514  | - | 73239 -> 69504 |
| 23:09:28 large-L-pwrite3k-230228 | 59fc0b85a5e7697c | c47c88d1a1 | finished after 420 s; pwrite: 3000 rounds ok, writes 6146  | - | 73547 -> 74279 |
| 23:34:00 large-L-fault3k-230943 | 59fc0b85a5e7697c | c47c88d1a1 | finished after 1457 s; faulttrunc1287: 3000 rounds ok  | - | 74170 -> 72430 |
| 23:41:22 large-M3r-pwrite-234002 | e2e01cfaddb3575b | 165df374d8 | finished after 80 s; pwrite: 300 rounds ok, writes 918  | - | 73127 -> 69729 |
| 23:47:00 large-M3r-pwrite3k-234122 | e2e01cfaddb3575b | 165df374d8 | panic KDL | PANIC: VMArea::Unwire(0x9dee2a7000, 0x1f000, 0): no such range | 73290 |
| 00:03:37 large-M3r-fault-234836 | e2e01cfaddb3575b | 165df374d8 | no result after 900 s and no KDL: diagnostic interrupt | - | 72136 |
| 00:03:56 large-M3r-fault-234836 | e2e01cfaddb3575b | 165df374d8 | panic KDL | PANIC: unhandled error! FAR=10f8fe49000 ELR=ffff0000000889f0 ESR=be000000 | 72136 |
| 00:28:31 large-M2-pwrite3k-002142 | 6149e4f90cfc0763 | 8f7a57ec5f | finished after 409 s; pwrite: 3000 rounds ok, writes 6040  | - | 73064 -> 70634 |
| 00:49:32 large-T-pwrite-004924 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 71366 |
| 21:02:10 metal-B-pwrite-210120 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 50 s; pwrite: 300 rounds ok, writes 644  | - | 2061916 -> 2067689 |
| 21:10:35 metal-B-pwrite3k-210350 | 487d70ae5c9994fb | pre-c47c88d1a1 | finished after 405 s; pwrite: 3000 rounds ok, writes 6438  | - | 2074023 -> 2080666 |
| 21:22:37 metal-L-pwrite-212147 | 59fc0b85a5e7697c | pre-c47c88d1a1 | finished after 50 s; pwrite: 300 rounds ok, writes 538  | - | 2061632 -> 2067018 |
| 21:27:59 metal-L-pwrite3k-212437 | 59fc0b85a5e7697c | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff000000171aa4 | 2071514 |
| 22:14:10 metal-A-pwrite-215909 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | no result after 900 s and no KDL: diagnostic interrupt | - | 2063418 |
| 22:14:29 metal-A-pwrite-215909 | 7dad651b5ed4cb3a | pre-c47c88d1a1 | panic KDL | PANIC: unhandled error! FAR=9d29f795e0 ELR=150246ee0e4 ESR=be000411 | 2063418 |
| 22:37:25 metal-M2-pwrite-223642 | 6149e4f90cfc0763 (by arm; no result file) | pre-c47c88d1a1 | panic KDL | PANIC: vm_page_fault: unhandled page fault in kernel space at 0x0, ip 0xffff000000171604 | - |
| 23:05:44 metal-M2-pwrite-230454 | 6149e4f90cfc0763 | c47c88d1a1 | finished after 50 s; pwrite: 300 rounds ok, writes 578  | - | 2063465 -> 2060873 |
| 23:06:59 metal-M2-fault-230609 | 6149e4f90cfc0763 | c47c88d1a1 | finished after 50 s; faulttrunc1287: 2000 rounds ok  | - | 2067722 -> 2069532 |
| 23:18:08 metal-M3-pwrite-231718 | d1b391efbc75b849 | 165df374d8 | finished after 50 s; pwrite: 300 rounds ok, writes 676  | - | 2065246 -> 2062678 |
| 23:18:58 metal-M3-fault-231808 | d1b391efbc75b849 | 165df374d8 | finished after 50 s; faulttrunc1287: 2000 rounds ok  | - | 2067576 -> 2071099 |
| 00:14:49 metal-M3r-pwrite-001404 | e2e01cfaddb3575b | 8f7a57ec5f | finished after 45 s; pwrite: 300 rounds ok, writes 578  | - | 2066439 -> 2069041 |
| 00:15:29 metal-M3r-fault-001449 | e2e01cfaddb3575b | 8f7a57ec5f | finished after 40 s; faulttrunc1287: 2000 rounds ok  | - | 2074169 -> 2067897 |
| 00:37:14 metal-T-pwrite-003700 | 94f5c716201a4721 | 8f7a57ec5f | panic KDL | PANIC: ASSERT FAILED (../src/system/kernel/vm/VMCache.cpp:1140): page->WiredCount() == 0 | 2061628 |
