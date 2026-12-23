# OpenROAD-3D extraction/STA/power evaluation for the merged 3D AES design.
set work $::env(WORK)
set ppa $work/ppa
file mkdir $ppa
read_lef $work/platform/tech.lef
read_lef $work/platform/cells_bottom.lef
read_lef $work/platform/cells_upper.lef
read_liberty $work/platform/libs/NangateOpenCellLibrary_typical.bottom.lib
read_liberty $work/platform/libs/NangateOpenCellLibrary_typical.upper.lib
read_def $work/conversion/merged.def
read_sdc /design/aes_cipher_top.sdc
write_def $ppa/final.def
write_verilog $ppa/final.v
define_process_corner -ext_model_index 0 X
extract_parasitics -ext_model_file $work/platform/nangate45_7x2_3d.rules
write_spef $ppa/final.spef
read_spef $ppa/final.spef
report_tns
report_wns
report_worst_slack
report_power
report_design_area
report_checks -path_delay max -group_count 3 -fields {slew cap input nets fanout} -format full_clock_expanded > $ppa/worst_paths.rpt
check_setup > $ppa/check_setup.rpt
exit
