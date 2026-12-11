# test_vb_port 对照表

`test_vb_port.cc` 的每一项断言对应固件里的真实位置。镜像逻辑若与固件
改动脱节，源码级断言（直接读真实文件）会先失败。

## 1. 页序（解析真实 `gauge/data.h` 的 PageId 枚举）

| 断言 | 固件位置 |
|---|---|
| 枚举顺序 King/Moto/弧形/圆形/健康/GPS/GT3/Retro/Radar/小智/诊断 | `data.h` enum PageId |
| `PAGE_COUNT  // 11` | `data.h` |
| GT3/Retro/Radar 在 6/7/8 连续 | `ui.cpp` drawPage `gt7Draw(p - PAGE_GT3)` 依赖 |
| 小智 9、诊断 10 | `data.h` |
| dtcReadOk/dtcIncomplete/dtcNegNrc/gpsCourse/gpsCourseValid/lastOkMs | `data.h`（V-A.5/V-B 字段） |
| battRestV/cornerSig/gaugeSig/tripResetAll 保留 | `data.h`（二期保留，V-B 曾删） |

## 2. NVS 迁移（镜像 `store.cpp` storeBegin + 源码校验）

| 用例 | 规则 |
|---|---|
| pageVer 0, lastPage 5 → 10 | V-A.5 诊断 5 → +4 得 9 → 10 |
| pageVer 0, lastPage 2/3/4 → 6/7/8 | V-A.5 GT3/Retro/Radar +4 |
| pageVer 0, lastPage 0/1 → 不变 | King/Moto 不动 |
| pageVer 1, lastPage 9 → 10；0/6/8 不变 | V-B 存量板只有诊断页后移 |
| pageVer 2 → 幂等，不再映射 | 已迁移不再动 |
| 源码含 `putUChar("pageVer", 2)`、`lastPage == 9`、`lastPage = 10`、pageVer==1 分支 | `store.cpp` |
| 生日 `"birth"` 键未动 | `store.cpp`（迁移只碰 lastPage） |

## 3. V-B 四页规则

| 断言 | 固件位置 |
|---|---|
| 挡位恒 `--`（vbGearStr 写死 `"--"`） | `vbpages.cpp` |
| DTC 三态：成功才按码数，否则“未知” | `vbpages.cpp` 健康页（dtcReadOk && !dtcIncomplete） |
| 罗盘箭头：gpsCourseValid 且车速 >2 km/h | `vbpages.cpp` GPS 页 |
| PID 无效显 `--`，不留旧值 | `vbpages.cpp` vbPidText |
| 源码含 obdPidValid/dtcReadOk/dtcIncomplete/gpsCourseValid/gpsFix 门控 | `vbpages.cpp` |
| 诊断页无数据源显 N/A；diagInvalidate/diagInvalidateRows 存在 | `diagpage.cpp` |
| ui.cpp 分发 vbDraw/diagDraw，接线 diagInvalidate（含药丸过期 34、35 行） | `ui.cpp` |
| HELP 显示 `(0-10` | `main.cpp` printHelp |
| 字库 774 字形（每档 769 → 774，+5 字：北/东/健/康/控） | `font_cjk.h` |
