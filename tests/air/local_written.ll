; SPDX-License-Identifier: MIT
; S10 port, round 177: written for this project. A local that holds a pointer and a number, handed to a function of the module that
; writes both, and read after it: what the callee wrote used to be lost without a word.
; RESULT | 413a3333 98918a83 00000009 766f6861 928b847d aea7a099 cac3bcb5 e6dfd8d1 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS the number 7 plus a word of the second buffer, and a word of the third
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%pair = type { ptr addrspace(1), i32, [2 x i32] }

define internal fastcc void @fills(ptr noundef %0, ptr addrspace(1) noundef %1, i32 noundef %2) noinline {
  %4 = getelementptr inbounds %pair, ptr %0, i64 0, i32 0
  store ptr addrspace(1) %1, ptr %4, align 8
  %5 = getelementptr inbounds %pair, ptr %0, i64 0, i32 1
  store i32 %2, ptr %5, align 8
  %6 = getelementptr inbounds %pair, ptr %0, i64 0, i32 2, i64 1
  store i32 9, ptr %6, align 4
  ret void
}

define void @local_written(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1, ptr addrspace(1) "air-buffer-no-alias" %2) {
  %4 = alloca %pair, align 8
  %5 = getelementptr inbounds %pair, ptr %4, i64 0, i32 0
  store ptr addrspace(1) %1, ptr %5, align 8
  %6 = getelementptr inbounds %pair, ptr %4, i64 0, i32 1
  store i32 1, ptr %6, align 8
  %7 = load ptr addrspace(1), ptr %5, align 8
  %8 = load i32, ptr addrspace(1) %7, align 4
  %9 = getelementptr inbounds i32, ptr addrspace(1) %2, i64 2
  call fastcc void @fills(ptr %4, ptr addrspace(1) %9, i32 7)
  %10 = load i32, ptr %6, align 8
  %11 = add i32 %10, %8
  store i32 %11, ptr addrspace(1) %0, align 4
  %12 = load ptr addrspace(1), ptr %5, align 8
  %13 = load i32, ptr addrspace(1) %12, align 4
  %14 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 1
  store i32 %13, ptr addrspace(1) %14, align 4
  %15 = getelementptr inbounds %pair, ptr %4, i64 0, i32 2, i64 1
  %16 = load i32, ptr %15, align 4
  %17 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 2
  store i32 %16, ptr addrspace(1) %17, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @local_written, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b2"}
