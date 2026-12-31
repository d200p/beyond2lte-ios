; SPDX-License-Identifier: MIT
; S10 port, round 177: written for this project (no shader of Apple's is in it). What a [[stitchable]] function takes and
; returns, as Metal's compiler writes it in the module (air_signature.c):
;    half4 layered(float2 position, Layer layer, constant float3x4 *turns, device const void *raw, sampler smp, depthcube<float> shadow)
;    struct Layer { texture2d<half, access::read_write> tex; float2 info[5]; Inner inner; }; struct Inner { uint n; packed bools b[3]; };
; and a second one that is only visible, which has nothing to say.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

define <4 x half> @layered(<2 x float> %0) {
  ret <4 x half> zeroinitializer
}

define float @plain(float %0) {
  %2 = fadd float %0, %0
  ret float %2
}

define void @quiet() {
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.visible = !{!2, !3, !4}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @layered, !5, !5, !10}
!3 = !{ptr @plain, !5, !5}
!4 = !{ptr @quiet, !5, !5, !11}
!5 = !{}
!10 = !{!"air.stitching_info", !20, !21, !22, !23, !24, !25, !26}
!11 = !{!"air.stitching_info", null, !27}
!20 = !{!"air.stitching_type", !30, null, null, null, null}
!21 = !{!"air.stitching_argument", !40, !"position"}
!22 = !{!"air.stitching_argument", !41, !"layer"}
!23 = !{!"air.stitching_argument", !42, !"turns"}
!24 = !{!"air.stitching_argument", !43, !"raw"}
!25 = !{!"air.stitching_argument", !44, !"smp"}
!26 = !{!"air.stitching_argument", !45, !"shadow"}
!27 = !{!"air.stitching_argument", !40}
!30 = !{!"air.vector_type", i32 8, i32 8, null, !50, i32 4}
!31 = !{!"air.vector_type", i32 8, i32 8, null, !51, i32 2}
!32 = !{!"air.struct_type", i32 64, i32 8, null, !"Layer", !60}
!33 = !{!"air.pointer_type", i32 8, i32 8, null, !52}
!34 = !{!"air.lvalue_reference_type", i32 8, i32 8, null, !53}
!35 = !{!"air.sampler_type", i32 8, i32 8, null}
!36 = !{!"air.depth_cube_type", i32 8, i32 8, null, !51, !"sample"}
!37 = !{!"air.texture_2d_type", i32 8, i32 8, null, !50, !"read_write"}
!38 = !{!"air.array_type", i32 40, i32 8, null, !31, i32 5}
!39 = !{!"air.struct_type", i32 8, i32 4, null, !"Inner", !61}
!40 = !{!"air.stitching_type", !31, null, null, null, null}
!41 = !{!"air.stitching_type", !32, null, null, null, null}
!42 = !{!"air.stitching_type", !33, null, null, null, null}
!43 = !{!"air.stitching_type", !34, null, null, null, null}
!44 = !{!"air.stitching_type", !35, null, null, null, null}
!45 = !{!"air.stitching_type", !36, null, null, null, null}
!50 = !{!"air.half_type", i32 2, i32 2, null}
!51 = !{!"air.float_type", i32 4, i32 4, null}
!52 = !{!"air.matrix_type", i32 48, i32 16, null, !51, i32 3, i32 4}
!53 = !{!"air.void_type", i32 0, i32 0, null}
!54 = !{!"air.uint_type", i32 4, i32 4, null}
!55 = !{!"air.bool_type", i32 1, i32 1, null}
!56 = !{!"air.array_type", i32 3, i32 1, null, !55, i32 3}
!60 = !{!62, !63, !64}
!61 = !{!65, !66}
!62 = !{!"air.record_field", i32 0, i32 8, !37, !"tex", null}
!63 = !{!"air.record_field", i32 8, i32 8, !38, !"info", null}
!64 = !{!"air.record_field", i32 48, i32 4, !39, !"inner", null}
!65 = !{!"air.record_field", i32 0, i32 4, !54, !"n", null}
!66 = !{!"air.record_field", i32 4, i32 1, !56, !"b", null}
