; SPDX-License-Identifier: MIT
; S10 port, round 160: written for this project (no shader of Apple's is in it). A local that could hold a pointer and holds
; only numbers, filled by a loop, as in the function that closes the edges of iOS's icons.
; EXPECTS one store, read back out of a local by its place: it does not fold, and it is not refused
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%layer = type { %picture, [5 x <2 x float>] }
%picture = type { ptr addrspace(1) }

define void @local_loop(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(2) "air-buffer-no-alias" %1) {
  %3 = alloca %layer, align 8
  call void @llvm.lifetime.start.p0(i64 48, ptr %3)
  br label %4

4:
  %5 = phi i32 [ 0, %2 ], [ %12, %4 ]
  %6 = zext i32 %5 to i64
  %7 = getelementptr inbounds float, ptr addrspace(2) %1, i64 %6
  %8 = load float, ptr addrspace(2) %7, align 4
  %9 = insertelement <2 x float> <float 0.0, float 1.0>, float %8, i64 0
  %10 = getelementptr inbounds %layer, ptr %3, i64 0, i32 1
  %11 = getelementptr inbounds [5 x <2 x float>], ptr %10, i64 0, i64 %6
  store <2 x float> %9, ptr %11, align 8
  %12 = add nuw nsw i32 %5, 1
  %13 = icmp eq i32 %12, 5
  br i1 %13, label %14, label %4

14:
  %15 = getelementptr inbounds %layer, ptr %3, i64 0, i32 1, i64 3
  %16 = load <2 x float>, ptr %15, align 8
  %17 = extractelement <2 x float> %16, i64 0
  store float %17, ptr addrspace(1) %0, align 4
  call void @llvm.lifetime.end.p0(i64 48, ptr %3)
  ret void
}

; the same local with a pointer in it: the numbers are memory, the pointer is kept beside them (round 169)
define float @with_pointer(ptr addrspace(1) %0, i64 %1) {
  %3 = alloca %layer, align 8
  store ptr addrspace(1) %0, ptr %3, align 8
  %4 = getelementptr inbounds %layer, ptr %3, i64 0, i32 1, i64 %1
  store <2 x float> zeroinitializer, ptr %4, align 8
  %5 = load ptr addrspace(1), ptr %3, align 8
  %6 = load float, ptr addrspace(1) %5, align 4
  ret float %6
}

; no computed index: a slot is no memory access at all, and answers this
define float @fixed(float %0) {
  %2 = alloca %layer, align 8
  %3 = getelementptr inbounds %layer, ptr %2, i64 0, i32 1, i64 2
  %4 = insertelement <2 x float> zeroinitializer, float %0, i64 0
  store <2 x float> %4, ptr %3, align 8
  %5 = load <2 x float>, ptr %3, align 8
  %6 = extractelement <2 x float> %5, i64 0
  ret float %6
}

; handed on: who takes it may do anything with it
define void @handed(i64 %0) {
  %2 = alloca %layer, align 8
  %3 = getelementptr inbounds %layer, ptr %2, i64 0, i32 1, i64 %0
  store <2 x float> zeroinitializer, ptr %3, align 8
  call void @taker(ptr %2)
  ret void
}

declare void @taker(ptr)
declare void @llvm.lifetime.start.p0(i64, ptr)
declare void @llvm.lifetime.end.p0(i64, ptr)

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @local_loop, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"answer"}
!6 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 32, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 32, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"float", !"air.arg_name", !"numbers"}
