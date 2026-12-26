; SPDX-License-Identifier: MIT
; S10 port, round 159: written for this project (no shader of Apple's is in it). Two functions that the pipeline gives: one
; is linked (effect.ll) and is called through a pointer handed to a helper, as RenderBox does; the other is not.
; EXPECTS 0x3e373101 at byte 0 (5 * 3 + 0x3e373029 + 200 + 1) and 7 at byte 4 (its own argument, and a note)
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

define void @calls(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(2) "air-buffer-no-alias" %1) {
  %3 = getelementptr inbounds i32, ptr addrspace(2) %1, i64 1
  %4 = tail call fastcc i32 @helper(i32 5, ptr nonnull @effect.MTL_VISIBLE_FN_REF, ptr addrspace(2) %3)
  store i32 %4, ptr addrspace(1) %0, align 4
  %5 = tail call i32 @other.MTL_VISIBLE_FN_REF(i32 7, ptr addrspace(2) %1)
  %6 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 1
  store i32 %5, ptr addrspace(1) %6, align 4
  ret void
}

define internal fastcc i32 @helper(i32 %0, ptr readonly %1, ptr addrspace(2) %2) {
  %4 = tail call i32 %1(i32 %0, ptr addrspace(2) %2)
  %5 = add i32 %4, 1
  ret i32 %5
}

declare i32 @effect.MTL_VISIBLE_FN_REF(i32, ptr addrspace(2)) section "air.externally_defined"
declare i32 @other.MTL_VISIBLE_FN_REF(i32, ptr addrspace(2)) section "air.externally_defined"

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!air.visible_function_references = !{!7, !8}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @calls, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint2", !"air.arg_name", !"answer"}
!6 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 16, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint4", !"air.arg_name", !"numbers"}
!7 = !{!"air.visible_function_reference", ptr @effect.MTL_VISIBLE_FN_REF, !"effect"}
!8 = !{!"air.visible_function_reference", ptr @other.MTL_VISIBLE_FN_REF, !"other"}
