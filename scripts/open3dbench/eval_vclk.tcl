# Uniform virtual-clock proxy STA for W_r6 merged 3D DEFs.
# Uniform policy (all cases):
#   - ideal virtual clock vclk period 1.0 ns applied to every register clock pin
#     via [all_registers -clock_pins] (no CTS, no clock-network latency)
#   - input delay 0.2 ns (20% of period) on all reconstructed input ports
#   - Open3DBench 7+7 proxy platform / OpenRCX rules / Nangate45 Liberty
set work $::env(WORK)
set ppa $work/ppa
file mkdir $ppa
read_lef $work/platform/tech.lef
read_lef $work/platform/cells_bottom.lef
read_lef $work/platform/cells_upper.lef
read_liberty $work/platform/libs/NangateOpenCellLibrary_typical.bottom.lib
read_liberty $work/platform/libs/NangateOpenCellLibrary_typical.upper.lib
read_def $work/conversion/merged.def
define_process_corner -ext_model_index 0 X
extract_parasitics -ext_model_file $work/platform/nangate45_7x2_3d.rules
write_spef $ppa/final.spef
read_spef $ppa/final.spef
create_clock -name vclk -period 1.0 [all_registers -clock_pins]
set_input_delay 0.2 -clock vclk [all_inputs]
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
check_setup > $ppa/check_setup.rpt
exit
