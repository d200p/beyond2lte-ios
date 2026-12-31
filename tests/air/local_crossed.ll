; SPDX-License-Identifier: MIT
; S10 port, round 177: written for this project. The pointer in a local depends on which way was taken, in a loop as well.
; RESULT | 5d564f48 98918a83 5d564f48 d0c9c2bb 5d564f48 0801faf3 cac3bcb5 e6dfd8d1 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS words of the second and of the third buffer in turn
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%one = type { ptr addrspace(1), i32 }

define void @local_crossed(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1, ptr addrspace(1) "air-buffer-no-alias" %2) {
  %4 = alloca %one, align 8
  %5 = getelementptr inbounds %one, ptr %4, i64 0, i32 0
  store ptr addrspace(1) %2, ptr %5, align 8
  br label %6

6:
  %7 = phi i32 [ 0, %3 ], [ %20, %17 ]
  %8 = load i32, ptr addrspace(1) %1, align 4
  %9 = add i32 %8, %7
  %10 = and i32 %9, 1
  %11 = icmp eq i32 %10, 0
  br i1 %11, label %12, label %13

12:
  store ptr addrspace(1) %1, ptr %5, align 8
  br label %17

13:
  %14 = zext i32 %7 to i64
  %15 = getelementptr inbounds i32, ptr addrspace(1) %2, i64 %14
  store ptr addrspace(1) %15, ptr %5, align 8
  %16 = getelementptr inbounds %one, ptr %4, i64 0, i32 1
  store i32 %7, ptr %16, align 8
  br label %17

17:
  %18 = load ptr addrspace(1), ptr %5, align 8
  %19 = getelementptr inbounds i32, ptr addrspace(1) %18, i64 1
  %20 = add i32 %7, 1
  %21 = load i32, ptr addrspace(1) %19, align 4
  %22 = zext i32 %7 to i64
  %23 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %22
  store i32 %21, ptr addrspace(1) %23, align 4
  %24 = icmp eq i32 %20, 6
  br i1 %24, label %25, label %6

25:
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @local_crossed, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b2"}
