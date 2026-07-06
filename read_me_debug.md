导出二进制
./scripts/read_coredump_from_flash.sh /dev/ttyACM0 coredump_raw.bin

解析
python "$IDF_PATH/components/espcoredump/espcoredump.py" info_corefile -t raw -c coredump_raw.bin build/lcd_layer_blending.elf