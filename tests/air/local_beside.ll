; SPDX-License-Identifier: MIT
; S10 port, round 169: written for this project (no shader of Apple's is in it). As local_loop, with the pointer put into the
; local and taken out again, as in the function that bends the glass of iOS's icons.
; RESULT | 221b140d 3e373029 5a534c45 766f6861 928b847d aea7a099 cac3bcb5 e6dfd8d1 | 766f6861 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS one store of a sum: a number out of the local by its place, and one read through the pointer the local kept
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%layer = type { %picture, [5 x <2 x float>] }
%picture = type { ptr addrspace(1) }

define void @local_beside(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1) {
  %3 = alloca %layer, align 8
  %4 = getelementptr inbounds %layer, ptr %3, i64 0, i32 0, i32 0
  store ptr addrspace(1) %1, ptr %4, align 8
  br label %5

5:
  %6 = phi i32 [ 0, %2 ], [ %13, %5 ]
  %7 = zext i32 %6 to i64
  %8 = getelementptr inbounds float, ptr addrspace(1) %1, i64 %7
  %9 = load float, ptr addrspace(1) %8, align 4
  %10 = insertelement <2 x float> <float 0.0, float 1.0>, float %9, i64 0
  %11 = getelementptr inbounds %layer, ptr %3, i64 0, i32 1
  %12 = getelementptr inbounds [5 x <2 x float>], ptr %11, i64 0, i64 %7
  store <2 x float> %10, ptr %12, align 8
  %13 = add nuw nsw i32 %6, 1
  %14 = icmp eq i32 %13, 5
  br i1 %14, label %15, label %5

15:
  %16 = getelementptr inbounds %layer, ptr %3, i64 0, i32 1, i64 3
  %17 = load <2 x float>, ptr %16, align 8
  %18 = extractelement <2 x float> %17, i64 0
  %19 = load ptr addrspace(1), ptr %3, align 8
  %20 = getelementptr inbounds float, ptr addrspace(1) %19, i64 6
  %21 = load float, ptr addrspace(1) %20, align 4
  %22 = fadd float %18, %21
  store float %22, ptr addrspace(1) %0, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @local_beside, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"answer"}
!6 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 32, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 32, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"numbers"}
