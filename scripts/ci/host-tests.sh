#!/usr/bin/env bash
# The kernel's host tests (no phone, no kernel needed), two at a time. Each test's output is printed whole when it ends;
# one that fails fails the build.
#
# TEST_PART (round 147): beside the compilation, all on one Mac, they took 15 to 28 minutes, and the kernel ten.
#   (nothing)   all of them
#   kernel      those that read the prepared kernel sources (their line has " xnu"): the workflow runs them beside the
#               compilation
#   2/3         the second of three parts of the others, each on a Mac of its own. A number after "#" is about how many
#               seconds a test takes there; without one it counts as 3. Each goes to the part with the least so far.
# host-tests.sh --list says which and runs nothing.
set -uo pipefail
cd "$(dirname "$0")/../.."
logs=out/ci-logs/tests
mkdir -p "$logs"
# A test that takes more than TEST_LIMIT seconds is stopped, with what it started, and named: twice (builds 158 and 159) one of the
# second part never ended, the Mac was taken away after 45 minutes, and its log with it. After the build of 160 again, limit and all:
# a test that keeps every core busy leaves none to the program that reports to GitHub, so they all give way to it (nice).
limited() {
  perl -e '$t = shift; $p = fork; if (!$p) { setpgrp(0, 0); exec @ARGV; exit 127 }
    $SIG{ALRM} = sub { kill "KILL", -$p; waitpid $p, 0; print "stopped after $t s: it never ended\n"; exit 124 };
    alarm $t; waitpid $p, 0; exit($? & 127 ? 1 : $? >> 8)' "${TEST_LIMIT:-900}" nice -n 15 bash -c "$1"
}
run_one() {
  local log="$1/$(printf '%s' "$2" | tr ' /' '__').log" start=$SECONDS
  if limited "$2" > "$log" 2>&1; then
    printf '== passed in %s s: %s\n%s\n' "$((SECONDS - start))" "$2" "$(cat "$log")"
  else
    printf '##[error]test failed: %s\n%s\n' "$2" "$(cat "$log")"
    return 1
  fi
}
export -f run_one limited
tests() {
  awk -v part="${TEST_PART:-}" '
    {
      line = $0; cost = 3
      if (match(line, / *#[0-9]+$/)) { cost = substr(line, RSTART); sub(/^ *#/, "", cost); line = substr(line, 1, RSTART - 1) }
      kernel = line ~ / xnu( |$)/
      if (part == "") { print line; next }
      if (part == "kernel") { if (kernel) print line; next }
      if (kernel) next
      split(part, p, "/")
      least = 1
      for (i = 2; i <= p[2]; i++) if (load[i] + 0 < load[least] + 0) least = i
      load[least] += cost
      if (least == p[1]) print line
    }' <<'TESTS'
python3 tests/test_ufs_queue.py 1 #40
python3 tests/test_ufs_queue.py 2 #30
python3 tests/test_ufs_queue.py 3 #120
python3 tests/test_ufs_queue.py 4 #110
python3 tests/test_ufs_queue.py 5 #270
python3 tests/test_ufs_queue.py 6 #270
python3 tests/test_ufs_queue.py 7 #90
python3 tests/test_ufs_queue.py 8 #350
python3 tests/test_ufs_queue.py broken/1 #90
python3 tests/test_ufs_queue.py broken/2 #130
python3 tests/test_ufs_queue.py broken/3 #120
python3 tests/test_ufs_queue.py broken/4 #140
python3 tests/test_ufs_queue.py broken/5 #240
python3 tests/test_ufs_queue.py broken/6 #35
python3 tests/test_ufs_queue.py broken/7 #250
python3 tests/test_ufs_queue.py broken/8 #70
python3 tests/test_camera_driver.py 1/3 #220
python3 tests/test_camera_driver.py 2/3 #280
python3 tests/test_camera_driver.py 3/3 #200
python3 tests/test_wifi_gen1.py #105
python3 tests/test_mfc_session.py #140
python3 tests/test_apfs_rw.py #300
python3 tests/test_apfs_rw.py broken #150
python3 tests/test_mfc_driver.py 1/3 #200
python3 tests/test_mfc_driver.py 2/3 #200
python3 tests/test_mfc_driver.py 3/3 #200
python3 tests/test_apfs_volume.py #133
python3 tests/test_grow_volume.py
python3 tests/test_shub.py #250
python3 tests/test_gnss_pipe.py #111
python3 tests/test_haptic.py #32
bash scripts/test-native-cache.sh #70
python3 tests/test_kbd_library.py #26
python3 tests/test_camera_transfer.py #15
python3 tests/test_camera_scale.py #10
python3 tests/test_camera_merge.py #300
python3 tests/test_camera_still.py #6
python3 tests/test_camera_look.py #160
python3 tests/test_camera_super.py #160
python3 tests/test_clock24.py #8
python3 tests/test_dark_widgets.py #2
python3 tests/test_camera_lenses.py #4
python3 tests/test_camera_app.py #3
python3 tests/test-input-poll.py #13
python3 tests/test_turn.py #11
python3 tests/test_fb_timing.py #10
python3 tests/test_wifi_diagnostics.py
python3 tests/test-native-cache-workers.py
python3 tests/test_native_cache_interactive.py
python3 tests/test_ufs_disk.py xnu --overlay
python3 tests/test_boot_policy.py xnu
python3 tests/test_early_console.py xnu
python3 tests/test_platform_error.py xnu
python3 tests/test_copy_window.py xnu
python3 tests/test_connect_wait.py xnu
python3 tests/test_acpm_diagnostics.py
python3 tests/test_rtc.py
python3 tests/test_clock_set.py
python3 tests/test_storage_registry.py #8
python3 tests/test_wifi_sta.py
python3 tests/test_wifi_scan_results.py
python3 tests/test_wifi_chanspec.py
python3 tests/test_wifi_result_time.py
python3 tests/test_wifi_assoc_done.py
python3 tests/test_wifi_scan_plan.py
python3 tests/test_net_kinds.py
python3 tests/test_net_queue.py
python3 tests/test_awdl.py
python3 tests/test_necp_platform.py
python3 tests/test_necp_signing.py
python3 tests/test_ios27_answers.py
python3 tests/test_patch_names.py
python3 tests/test_sha1_provider.py
python3 tests/test_panic_log.py
python3 tests/test_aks_core.py
python3 tests/test-aks-adapter.py
python3 tests/test-aks-client.py
python3 tests/test_code_crypto.py
python3 tests/test_xts.py
python3 tests/test_vault.py
python3 tests/test_code_engine.py
python3 tests/test_backlight_model.py
python3 tests/test_backlight_withdraw.py
python3 tests/test_usb_gadget.py
python3 tests/test_socket_path.py
python3 tests/test_wifi_erom.py
python3 tests/test_wifi_crypto.py
python3 tests/test_boot_payload.py
python3 tests/test_platform_uuid.py
python3 tests/test_battery_model.py
python3 tests/test_blocks_off.py
python3 tests/test_gpu_power.py
python3 tests/test_guard.py
python3 tests/test_charge.py
python3 tests/test_pad.py #30
python3 tests/test_sd.py #30
python3 tests/test_bus_free.py
python3 tests/test_panel_meter.py
python3 tests/test_touch_power.py
python3 tests/test_touch_tap.py
python3 tests/test_two_taps.py
python3 tests/test_island.py
python3 tests/test_code_lock.py
python3 tests/test_raise.py
python3 tests/test_safe_start.py
python3 tests/test_always_on.py
python3 tests/test_gyro_frame.py
python3 tests/test_dark.py
python3 tests/test_panel_power.py
python3 tests/test_sensors.py
python3 tests/test_cores.py
python3 tests/test_idle_down.py
python3 tests/test_chip_rest.py
python3 tests/test_sleep.py
python3 tests/test_static_memory.py
python3 tests/test_old_copies.py
python3 tests/test_thermistor.py
python3 tests/test_gpu_bench.py
python3 tests/test_targets_dropped.py
python3 tests/test_haptics_announce.py
python3 tests/test_torch_model.py
python3 tests/test_power.py
python3 tests/test-input-transfer.py
python3 tests/test_exec_gpu_ui.py
python3 tests/test_exec_devices.py
python3 tests/test_fence.py
python3 tests/test-lifecycle.py
python3 tests/test_random_seed.py
python3 tests/test_sandbox_identity.py
python3 tests/test-sandbox-extensions.py
python3 tests/test_volume_folders.py
python3 tests/test_dirlseek.py
python3 tests/test_hakios_dev.py
python3 tests/test_bt_slot.py
python3 tests/test_bt_site.py
python3 tests/test_bt_h4.py
python3 tests/test_vtenc.py
python3 tests/test_vtenc_car.py
python3 tests/test_vtenc_hw.py
python3 tests/test_hid_report.py
python3 tests/test_hid_gamepad.py
python3 tests/test_swift_clock.py
python3 tests/test_fix_jcvt.py
python3 tests/test_fix_coreimage.py
python3 tests/test_fix_objc_cache.py
python3 tests/test_webkit_jit.py #60
python3 tests/test_noreturn.py
python3 tests/test_remote_key.py
python3 tests/test_acpm.py
python3 tests/test-input-init.py
python3 tests/test_wl_owner.py
python3 tests/test_plain_calls.py
python3 tests/test_say_limit.py
python3 tests/test_argument_buffers.py
python3 tests/test_drm_mapping.py
python3 tests/test_metal_handlers.py
python3 tests/test_texture_swizzle.py
python3 tests/test_pan_push_ubo.py
python3 tests/test_pan_sampler_count.py
python3 tests/test_pan_beside.py
python3 tests/test_speaker_sound.py
python3 tests/test_audio_two_speakers.py
python3 tests/test_amp_plan.py
python3 tests/test_jack.py
python3 tests/test_jack_plugin.py
python3 tests/test_film_sound.py
python3 tests/test_camera_turn.py
python3 tests/test_nfc.py
python3 tests/test_nfc_reader.py #40
python3 tests/test_ubo_compact.py
python3 tests/test_bt_traffic.py
python3 tests/test_bt_lescan.py
python3 tests/test_bt_rest.py
python3 tests/test_bt_speed.py
python3 tests/test_bt_links.py
python3 tests/test_miss.py
python3 tests/test_ycc.py
python3 tests/test_pass_clock.py
python3 tests/test_ra_forget.py #52
python3 tests/test_live_lists.py
python3 tests/test_small_numbers.py
python3 tests/test_written.py
python3 tests/test_surface_at.py
python3 tests/test_kernel_room.py
python3 tests/test_const_table.py
python3 tests/test_varying_places.py
python3 tests/test_threadgroup_places.py
python3 tests/test_air_uses.py
python3 tests/test_air_places.py
python3 tests/test_air_sets.py
python3 tests/test_air_reader.py #5
python3 tests/test_air_results.py
python3 tests/test_bindless.py
python3 tests/test_air_signature.py
python3 tests/test_host_tests.py
python3 tests/test_shub_slot.py
python3 tests/test_narrow_varyings.py
python3 tests/test_gic_spi.py
python3 tests/test_mali_irq.py
python3 tests/test_mali_core.py
python3 tests/test_mfc_slot.py
python3 tests/test_mfc_rate.py
python3 tests/test_mfc_enc_same.py
python3 tests/test_video_facts.py
python3 tests/test_video_answer.py
python3 tests/test_linear_fill.py
python3 tests/test_scratch_stores.py
python3 tests/test_mg_refresh.py
python3 tests/test_work_interval_turns.py
python3 tests/test_orientation_start.py
python3 tests/test_battery_age.py
python3 tests/test_surface_layout.py
python3 tests/test_surface_event.py
python3 tests/test_pace.py
python3 tests/test_answer.py
python3 tests/test_cputop.py
python3 tests/test_task_memory.py
python3 tests/test_kernel_checks.py
python3 tests/test_flip.py
python3 tests/test_told.py
python3 tests/test_scaler.py
python3 tests/test_air_numbers.py
python3 tests/test_after_scion.py
python3 tests/test_framebuffer_swap.py
python3 tests/test_touch_inset.py
python3 tests/test_touch_still.py
python3 tests/test_touch_pace.py
python3 tests/test_ufs_shared_pages.py
python3 tests/test_unpack.py
python3 tests/test_apfs_unpack.py
python3 tests/test_two_samples.py
python3 tests/test_native_metallib.py
python3 tests/test_reflection.py
python3 tests/test_constants_dictionary.py
python3 tests/test_app_snapshots.py
python3 tests/test_window_corners.py
python3 tests/test_app_picture.py #60
python3 tests/test_app_surface_file.py
python3 tests/test_wide_constants.py
python3 tests/test_metal_source.py
python3 tests/test_metal_stitched.py
python3 tests/test_protocol_list.py
python3 tests/test_h264.py #30
python3 tests/test_texture_memory.py
python3 tests/test_texture_source.py
python3 tests/test_metal_shown.py
python3 tests/test_air_sincos.py
python3 tests/test_air_rgb10a2.py
python3 tests/test_module_once.py
python3 tests/test_graphics_limit.py
python3 tests/test_disk_cache_names.py
python3 tests/test_wifi_signal.py
python3 tests/test_wifi_link_rest.py
python3 tests/test_wifi_sleep.py
python3 tests/test_wifi_doze.py
python3 tests/test_wifi_beacons.py #63
python3 tests/test_wake_pins.py #78
python3 tests/test_idle_chips.py
python3 tests/test_colours.py
python3 tests/test_framebuffer_queries.py
python3 tests/test_low_power.py
python3 tests/test_weak_notice.py
python3 tests/test_user_ethernet.py
python3 tests/test_heap_rest.py
python3 tests/test_moving.py
python3 tests/test_gpu_ease.py
python3 tests/test_mem_ease.py
python3 tests/test_gpu_car_rest.py
python3 tests/test_smc.py
python3 tests/test_light_colour.py
python3 tests/test_wifi_open.py
python3 tests/test_respawn.py
python3 tests/test_pixel_shift.py
bash tests/test-persistent-log.sh
python3 tests/test_jetsam_graphics_limit.py
python3 tests/test_exception_classes.py
python3 tests/test_bt_serve.py
python3 tests/test_hid_client_lifetime.py
python3 tests/test_fb_vsync.py
python3 tests/test_surface_races.py
python3 tests/test_surface_properties.py
python3 tests/test_mali_recover.py
python3 tests/test_mali_ask.py
python3 tests/test_torch_heat.py
python3 tests/test_slow_bus.py
python3 tests/test_ram_lookup.py
python3 tests/test_sensor_service.py
python3 tests/test_steps.py #15
python3 tests/test_motion_types.py
python3 tests/test_product_id.py
python3 tests/test_wifi_air.py
python3 tests/test_wifi_cell.py
python3 tests/test_gnss_slot.py
python3 tests/test_gnss_service.py
python3 tests/test_camera_model.py
python3 tests/test_camera_slot.py
python3 tests/test_camera_isp.py
python3 tests/test_camera_exif.py
python3 tests/test_camera_white.py
python3 tests/test_camera_steady.py
python3 tests/test_camera_colours.py
python3 tests/test_camera_af.py
python3 tests/test_camera_ae.py
python3 tests/test_camera_bracket.py
python3 tests/test_camera_stage.py
python3 tests/test_camera_whole.py #68
python3 tests/test_camera_night.py
python3 tests/test_camera_live.py
python3 tests/test_camera_film_steady.py
python3 tests/test_camera_raw.py
python3 tests/test_camera_shade.py
python3 tests/test_camera_sixty.py
python3 tests/test_camera_hdr.py
python3 tests/test_camera_films.py
python3 tests/test_camera_spaces.py
python3 tests/test_camera_graphs.py
python3 tests/test_camera_stop.py
python3 tests/test_ipa_sign.py
python3 tests/test_ipa_zip.py
python3 tests/test_ipa_install.py
python3 tests/test_usb_install.py
python3 tests/test_weights.py
python3 tests/test_metal_objects.py
python3 tests/test_metal_gaps.py
python3 tests/test_function_constants.py
python3 tests/test_metal_wait.py
python3 tests/test_metal_left.py
python3 tests/test_metal_answers.py
python3 tests/test_metal_families.py
python3 tests/test_sampler_levels.py
python3 tests/test_indirect.py
python3 tests/test_shared_buffer.py
python3 tests/test_visibility.py
python3 tests/test_air_lod.py
python3 tests/test_mic.py
python3 tests/test_mic_dev.py
python3 tests/test_mic_eq.py
bash scripts/test-ufs-transport.sh
python3 tests/test_mali_chain.py
python3 tests/test_clusters.py
python3 tests/test_try_mark.py
python3 tests/test_pass_again.py
python3 tests/test_behind.py
python3 tests/test_ahead.py
python3 tests/test_first.py #40
TESTS
}
case "${TEST_PART:-}" in
  '' | kernel | 1/[1-9] | 2/[2-9] | 3/[3-9] | 4/[4-9]) ;;
  *) echo "##[error]host tests: no part ${TEST_PART}"; exit 1 ;;
esac
if [[ "${1:-}" == --list ]]; then tests; exit; fi
[[ -n "$(tests)" ]] || { echo "##[error]host tests: part ${TEST_PART:-all} is empty"; exit 1; }
tests | xargs -P "${TEST_JOBS:-2}" -I{} bash -c 'run_one "$0" "$1"' "$logs" {}
status=$?
[[ $status == 0 ]] && echo "host tests${TEST_PART:+ ($TEST_PART)}: all passed in $SECONDS s" || echo "##[error]host tests failed"
exit $status
