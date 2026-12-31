; SPDX-License-Identifier: MIT
; S10 port, round 177: written for this project. A function of the module chosen while the shader runs, one of three, and one of two
; buffers handed to a function that reads and writes it (after Scion's ee0035d47, whose own test kernels are not here).
; RESULT | a1938577 6ff8ed1b e0e0e0e3 e0e0e0e4 8274665c 4da084c8 00000006 00000007 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c 00000007 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb e0e0e0e4 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS a sum, a product or a difference, and a word written into the buffer that was chosen
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

define internal fastcc i32 @sum(ptr addrspace(1) %0, i32 %1) noinline {
  %3 = load i32, ptr addrspace(1) %0, align 4
  %4 = add i32 %3, %1
  ret i32 %4
}

define internal fastcc i32 @product(ptr addrspace(1) %0, i32 %1) noinline {
  %3 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 1
  %4 = load i32, ptr addrspace(1) %3, align 4
  %5 = mul i32 %4, %1
  ret i32 %5
}

define internal fastcc i32 @difference(ptr addrspace(1) %0, i32 %1) noinline {
  %3 = load i32, ptr addrspace(1) %0, align 4
  %4 = sub i32 %1, %3
  %5 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 5
  store i32 %4, ptr addrspace(1) %5, align 4
  ret i32 %4
}

define void @call_chosen(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1, ptr addrspace(1) "air-buffer-no-alias" %2) {
  br label %4

4:
  %5 = phi i32 [ 0, %3 ], [ %18, %4 ]
  %6 = load i32, ptr addrspace(1) %1, align 4
  %7 = add i32 %6, %5
  %8 = and i32 %7, 3
  %9 = icmp eq i32 %8, 0
  %10 = icmp eq i32 %8, 1
  %11 = select i1 %10, ptr @product, ptr @difference
  %12 = select i1 %9, ptr @sum, ptr %11
  %13 = and i32 %7, 4
  %14 = icmp eq i32 %13, 0
  %15 = select i1 %14, ptr addrspace(1) %1, ptr addrspace(1) %2
  %16 = call fastcc i32 %12(ptr addrspace(1) %15, i32 %7)
  %17 = zext i32 %5 to i64
  %18 = add i32 %5, 1
  %19 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %17
  store i32 %16, ptr addrspace(1) %19, align 4
  %20 = icmp eq i32 %18, 8
  br i1 %20, label %21, label %4

21:
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @call_chosen, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b2"}
