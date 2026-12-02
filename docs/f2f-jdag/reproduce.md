# 真实运行接口与复现命令

从仓库根目录执行。以下接口均已通过本地源码或 `--help` 核对。正式已执行命令及文件指纹以每次 `.process.json`、`process.json` 和 `config/r13/provenance.json` 为准。示例中 `reproduce-r13` 是新的输出编号，运行前应确保不存在；不能覆盖正式 `final-r13/` 或历史目录。

## 编译与测试

```bash
cmake -S src -B build-jdag -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DCUGR_NATIVE_3D=ON -DCUGR_JDAG_NET_PROFILE=OFF
cmake --build build-jdag -j 8
ctest --test-dir build-jdag --output-on-failure
```

实际构建为 C++14、Release `-O3 -DNDEBUG`，正式路由器静态链接。原始 FLUTE 查找表位于 `flute/POWV9.dat` 和 `flute/POST9.dat`。`native_replay`、`native_jdag_controls`、`native_jdag_dag_snapshot` 均由同一 CMake 构建生成。

## 新模式全局布线

```bash
python3 scripts/native_bench.py result-3/finalopt/config/r13/route tests/native/benchmark-array.json result-3/finalopt/reproduce-r13 --options tests/native/f2f-jdag-options.json --seed-seconds 1200 --stage-seconds 15 --master-seconds 15 --threads 1 --jobs 1 --cases aes tinyRocket ethmac mor1kx jpegencode ariane bp
```

配置文件中的 `stage_seconds=120` 会覆盖命令行的 manifest 初始值，因此实际 Stage 2、Stage 3 各有 120 秒；每网 5 秒、每次构图候选节点 250000、门户宽度 4 是计算预算，不是 HBT 使用数量上限。Stage 2 合并基础和扩展两图，合并后的节点数可大于单次构图上限。原始阶段预算和实际嵌套范围见 metrics.md。主实验 Profile 关闭。

冻结、目录保护及指纹记录的等价入口：

```bash
python3 scripts/jdag_experiments.py formal --revision r13 --label reproduce-r13
```

该入口要求配置与冻结数据一致，不会修改原始输入。未布通或有溢出仍保存所有实际输出，不能作为 SUCCESS。

## 独立资源与端点回放

```bash
result-3/finalopt/config/r13/native_replay result-3/finalopt/reproduce-r13/aes/manifest.json result-3/finalopt/reproduce-r13/aes/output/route_edges.tsv result-3/finalopt/reproduce-r13/aes/replay-new.json
python3 scripts/native_check.py result-3/finalopt/reproduce-r13/aes/manifest.json result-3/finalopt/reproduce-r13/aes/output
```

对于明确记录为部分结果或仍有溢出的输出，回放程序另有 `--jdag-intermediate <net_methods.tsv>` 诊断模式；它不会将溢出或未连通标记为完整成功。默认严格回放要求全部资源和端点合法，全部释放后账本键数为零。

## 详细布线

```bash
python3 scripts/native_detail_batch.py /home/wanghh/h3d/OpenROAD/bazel-bin/openroad result-3/finalopt/reproduce-r13 result-3/finaloptdetail/reproduce-r13 /home/wanghh/h3d/OpenROAD/h3d_drt_validation/run_002 --threads 8 --jobs 1 --cases aes tinyRocket ethmac mor1kx jpegencode ariane bp
```

两个 Die 同时运行时各请求 8 线程，总请求 16。脚本依据本次真实全局结果产生派生 DEF 和 HBT 接入配置，不复用旧 HBT 分配。详细运行失败保留日志。全局回放、每侧 DRC、独立几何和跨 Die 联合连通分别验证。

## 消融及固定资源快照

```bash
python3 scripts/jdag_experiments.py ablation --revision r13 --cases aes ethmac ariane bp --variants sequential fixed-portal no-augmentation no-maze
python3 scripts/jdag_studies.py controls --revision r13 --global-dir result-3/finalopt/final-r13
python3 scripts/jdag_coverage_benchmark.py --output result-3/finalopt/performance/coverage-reproduce-r13
```

前两条对应已声明的固定消融目录，若已有完整结果，来源相同时允许复用；中断和不兼容来源明确拒绝覆盖。需要新的独立重复实验时应使用新编号。快照比较保存完整节点、弧、终端、代理与物理回溯的无损压缩文本，默认旧元数据参考二进制位于 `config/r12/native_jdag_dag_snapshot`。`native_jdag_controls` 采样首批稳定 Net ID，按引脚规模分层，生成三次独立进程记录和候选物理边表。参考／优化的执行顺序交替；构图、求解和物理校验口径分别说明。

## 显式敏感性实验

```bash
python3 scripts/jdag_studies.py sensitivity --revision r13 --output result-3/finalopt/sensitivity/reproduce-hbt2 --parameter hbt --value 2 --cases aes ethmac
```

支持 `hbt`、`via`、`pitch`、`portal`、`rounds`。改变参数只生成新 manifest，不写原始 LEF/DEF。`pitch=2/4` 改变实验阵列密度，原始最小间距仍为 3 µm，不能混入正式 3 µm 主实验对照。没有真实工艺数据支持的尺寸不人工补造。

## 统计、图与报告

```bash
python3 scripts/jdag_summary.py --revision r13 --global-dir result-3/finalopt/final-r13 --detail-dir result-3/finaloptdetail/final-r13 --verify
python3 scripts/jdag_report.py --revision r13
/home/wanghh/miniconda3/envs/association/bin/python scripts/jdag_figures.py --revision r13
```

验证应在正式计时任务结束后执行，避免相互争用。汇总始终保留七例；未运行、失败及未知数字不替换为零。图保留来源 CSV 的原始字节副本和 SHA256，未完成数据不绘制虚假曲线。`active-results.json` 指向本次正式来源，默认汇总读取该索引。

当前自动串行队列入口是 `jdag_campaign.py --revision r13 --label final-r13`；它先完成七例全局和独立回放，再执行七例详细及 V3 无 HBT 非增保护的详细对照。`jdag_studies.py run --revision r13 --global-dir result-3/finalopt/final-r13 --wait-campaign` 等待上述队列后运行控制、同名义总预算、消融、敏感性及诊断剖析。`jdag_finalize.py --revision r13 --watch` 等待全部队列结束才执行最终全量验证和绘图，所有状态以实际收据为准。

## 未执行成功的接口

H3D `h3d-dp` 的真实七例运行因缺少可信 HBT pad_size_dbu（焊盘尺寸）被拒绝；日志在 `baseline/h3d/`。不能通过猜测尺寸使其表面可运行。TSan 链接缺少 `libtsan_preinit.o`；完整 ASan/UBSan 执行存在 Boost 静态初始化告警，泄漏检测因环境限制关闭。这些项目均未记为无告警验证成功。
