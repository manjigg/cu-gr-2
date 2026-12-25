# OpenROAD-3D extraction/STA/power evaluation for the merged AES design.
set work $::env(WORK)
set ppa $work/ppa
file mkdir $ppa
set sdc_file /design/aes_cipher_top.sdc
if {[info exists ::env(SDC_FILE)] && [string length $::env(SDC_FILE)] > 0} {
  set sdc_file $::env(SDC_FILE)
}
read_lef $work/platform/tech.lef
read_lef $work/platform/cells_bottom.lef
read_lef $work/platform/cells_upper.lef
read_liberty $work/platform/libs/NangateOpenCellLibrary_typical.bottom.lib
read_liberty $work/platform/libs/NangateOpenCellLibrary_typical.upper.lib
read_def $work/conversion/merged.def
read_sdc $sdc_file
write_def $ppa/final.def
write_verilog $ppa/final.v
define_process_corner -ext_model_index 0 X
extract_parasitics -ext_model_file $work/platform/nangate45_7x2_3d.rules
write_spef $ppa/final.spef
read_spef $ppa/final.spef
puts "=== TIMING_SETUP"
report_tns -digits 6
report_wns -digits 6
report_worst_slack -max -digits 6
puts "=== TIMING_HOLD"
report_worst_slack -min -digits 6
report_power
report_design_area
report_checks -path_delay max -group_count 10 -fields {slew cap input nets fanout} -format full_clock_expanded > $ppa/worst_paths.rpt
report_checks -path_delay min -group_count 5 -fields {slew cap input nets fanout} -format full_clock_expanded > $ppa/hold_paths.rpt
report_checks -path_delay max -group_count 20 -format json > $ppa/worst_paths.json
report_checks -path_delay min -group_count 20 -format json > $ppa/hold_paths.json
report_clock_skew -setup -digits 6 > $ppa/clock_skew_setup.rpt
report_clock_skew -hold -digits 6 > $ppa/clock_skew_hold.rpt
check_setup > $ppa/check_setup.rpt
exit
