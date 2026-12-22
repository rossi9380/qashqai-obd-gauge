# Qashqai OBD Gauge · 逍客 OBD 仪表

**作者 Author：by：抖音搜索啊赛 · by: Douyin search Asai · rossi9380** ｜ 仪表自有部分非商业许可，商用须同意（见 [LICENSE](LICENSE)）

**一块 ¥135 自己做的车载仪表**：ESP32-S3 + 2.8 寸彩屏，插上 OBD 口就能看 12 页主题仪表、听报警、清故障码，还带 CAN 监听、GPS 和语音助手页。为 2017 款日产逍客（J11，2.0L + CVT）实车开发，读不到的数据一律显示 `--`，绝不编假数据。

> [English](README_EN.md) · [使用手册](MANUAL.md) · [Manual (EN)](MANUAL_EN.md) · [物料清单 BOM](BOM.md) · [BOM (EN)](BOM_EN.md) · [接线图](docs/接线图.md)

![King 公路之王](docs/screenshots/01-king.png)

## 功能亮点

- **12 页主题一键切换**：公路之王 / 机车风 / 弧形 / 弧形新页 / 转速页 / 健康 / GPS / GT3 / Retro / 简表 / 小智语音页 / 系统诊断，实体按钮短按换页，开机 6 秒自检扫表。
- **真实 OBD 数据**：转速、车速、水温、电压、负荷、进气温度、点火提前角、油门踏板、燃油修正、平均油耗、本趟里程等；ECU 不支持或没连上就显示 `--`。
- **CAN 监听（只收不发）**：看 OBD 读不到的挡位、车门、转向灯等广播信号，可录制并导出原始帧，自己标定新信号。
- **报警有声有字**：暖车、超转速、水温/电压异常分别用不同组数的滴滴声 + 横幅字幕提醒；新故障码出字幕不乱响。
- **清故障码带三重保护**：仅车速 0 + 熄火通电时开放，清前自动存码进日志，清后复读验证；长按清码先在屏上确认、防误清。故障灯未亮的历史码显示为「存码 N 个·灯未亮」，不吓人。
- **语音助手页（安静模式）**：唤醒词默认关闭（开车听歌不误触发），长按按钮 1 秒后台对话、不离开当前仪表页，顶部横幅显示「我在听/思考中/没听清」；自动事件（报警/熄火/暖车）不主动说话、不自己切页，只留横幅/滴滴/结束页。语音换页、查数据、讲故障码、记事、行程总结等工具已接好（需联网到小智服务器，见「已知问题」）。想开唤醒词见手册 5.2。
- **天气与时钟**：Open-Meteo 公开接口免密钥，GPS 定位定城市；无定位时用可改的默认城市（缺省北京），天气首次失败 30 秒重试。时间 GPS/网络双源互为兜底，谁有源用谁，都没有显 `--:--`。
- **细节**：夜间自动调亮度、板载 RGB 灯跟转速变色、DS18B20 车内温度、熄火约 3 秒出告别屏显 8 秒带本趟小结、生日问候（自己设）、行车日志存板载 LittleFS。
- **深度休眠**：熄火 5 分钟进深度休眠省电，开门/按钮/定时三路唤醒（实车唤醒待验，见已知问题）。
- **暖车静默**：运行满 2 分钟或水温到 60℃ 任一满足即暖车完成，只闪横幅，不播报不切页。语音回答加了预缓冲防卡顿（开口慢约半秒换整段流畅）；语音切到仪表页后不会被自动拉回小智页。
- **GPS 全信息页**：实时轨迹自动等比例缩放、轨迹框右下小指南针随航向转、定位精度（HDOP）、2D/3D、GPS/北斗分星座用星、每星信号柱、GPS 车速与仪表车速对照、时间来源显示。停车位置熄火自动存、显示距离与方位。
- **语音查全量数据**：屏幕上能看到的数据基本都能问（卫星数、车速、转速、负荷、档位、车门、转向灯等），没数据时如实说没有、不念旧值。
- **家里卡默认「未配置」**：不连任何服务、不带任何个人账号/地址；想接自己的智能家居，手册里有接法。

## 12 页主题画廊

| | | |
|---|---|---|
| ![King](docs/screenshots/01-king.png) | ![Moto](docs/screenshots/02-moto.png) | ![Arc](docs/screenshots/03-arc.png) |
| **0 · King 公路之王** — 纯黑底、左侧长条信息列 + 右侧大圆转速表，人物随转速变表情 | **1 · Moto 机车风** — 转速扫弧 + 历史曲线 | **2 · Arc 弧形** — 弧形转速带 + 数据格 |
| ![Arc新页](docs/screenshots/04-arc2.png) | ![转速页](docs/screenshots/05-tach.png) | ![Health](docs/screenshots/06-health.png) |
| **3 · Arc 弧形新页** — 粗琥珀弧带、座舱温度、底栏大字 | **4 · 转速页** — 大头像四表情随转速联动 | **5 · Health 健康** — 健康状态卡片（油量位已换运行时间） |
| ![GPS](docs/screenshots/07-gps.png) | ![GT3](docs/screenshots/08-gt3.png) | ![Retro](docs/screenshots/09-retro.png) |
| **6 · GPS** — 轨迹/指南针/HDOP/分星座用星/信号柱（截图为无定位状态） | **7 · GT3** — 顶部圆形点转速条（醒目配色）+ 双括号弧联动转速 + 中央大车速 | **8 · Retro** — 复古风表盘 |
| ![简表](docs/screenshots/10-simple.png) | ![小智](docs/screenshots/11-xiaozhi.png) | ![诊断](docs/screenshots/12-diag.png) |
| **9 · 简表** — 六大格（车速/转速/水温/电压/负荷/进气温度）一眼看全 | **10 · 小智** — 时间、天气、车辆卡（家里卡默认未配置） | **11 · 诊断** — 系统状态与诊断信息 |

截图为 320×240 本版固件主机渲染帧（示例数据；GPS 页为无定位状态、坐标不公开，小智页家里卡未配置）。12 页已齐，旧版 Circular / Radar 两页已删除。

## 硬件与 BOM

| 件 | 说明 |
|---|---|
| 主板 | LCDWiki ES3N28P（ESP32-S3 N16R8，2.8 寸 ILI9341 320×240 无触摸，ES8311 音频 + 板载喇叭） |
| CAN 收发 | SN65HVD230 模块（TX IO14 / RX IO21，到货拔掉 120Ω 终端跳线帽） |
| GPS | ATGM336H 北斗双模 + 外置天线（9600 波特，3.3V 供电） |
| 温度 | DS18B20（IO2，4.7kΩ 上拉，测车内温度） |
| 供电 | Mini560 降压 5V（OBD 16 脚 +12V 经 2A 保险丝取电） |
| 换页按钮 | 12mm 自复位金属按钮（IO3） |
| 外壳 | 3D 打印三件式壳体 + 底座 + 倾斜件，`case/` 共 6 个 STL（含总装预览） |

完整清单 14 项、实付 **¥135.49**（不含打印费约 ¥20–30），见 [BOM.md](BOM.md)。**没有超级电容**：熄火即断电，打火电压跌落可能重启一次，属本设计现状。

## 接线

![接线图一：供电 + CAN（v11，无电容）](docs/接线图-图一-供电CAN.png)

![接线图二：外设](docs/接线图-图二-外设.png)

要点：OBD 16 脚 +12V → 2A 保险丝 → Mini560 → 5V；4 脚地；6 脚 CAN-H（绿）、14 脚 CAN-L（蓝）。GPS 供电必须走 3.3V，绝不能接 5V。烧固件插 USB 前先断车电。完整说明与装配顺序见 [docs/接线图.md](docs/接线图.md) 和 [docs/装配步骤.md](docs/装配步骤.md)。

## 快速上手

> **两种用法**：① 直接下载预编译固件——到 [Releases](https://github.com/rossi9380/qashqai-obd-gauge/releases) 页下载 zip，解压出 `merged-binary.bin`，一条命令烧到 `0x0`：`esptool.py --chip esp32s3 -p /dev/ttyACM0 write-flash 0x0 merged-binary.bin`（bootloader/分区表/assets 都已合并在里面）。② 源码编译——按下面步骤自己编，烧 5 个文件。

1. 按 [BOM.md](BOM.md) 买齐、按接线图接线装壳。
2. 装 ESP-IDF **6.1**（[官方文档](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32s3/get-started/)，不要用 5.x），编译：

   ```bash
   source $IDF_PATH/export.sh
   python3 scripts/build.py es3n28p-gauge
   ```

   首次构建会自动下载托管组件（数百 MB，需联网、耗时较长），之后增量构建很快。
3. 烧录 5 个文件，**assets 分区不能漏**（唤醒模型 + 字体在里面，漏烧则语音唤醒静默失效）：

   ```bash
   idf.py -p /dev/ttyACM0 flash
   # 或手动 esptool（地址与分区表 partitions/v2/16m-gauge.csv 一致）：
   esptool.py --chip esp32s3 -p /dev/ttyACM0 write-flash \
     0x0      build/bootloader/bootloader.bin \
     0x8000   build/partition_table/partition-table.bin \
     0xd000   build/ota_data_initial.bin \
     0x10000  build/xiaozhi.bin \
     0x810000 build/generated_assets.bin
   ```
4. 通电自检约 6 秒；串口（USB CDC，115200）发 `HELP` 看命令。配 WiFi：`WIFICFG` 开配网热点，或 `WIFISAVE <WiFi名> <密码>`。
5. 上车插 OBD，点火即用。短按按钮换页，长按 1 秒唤醒语音助手，长按 3 秒进 CAN 录制/清码分支（见手册）。

主机测试（不需要板子）：`bash tests/run_tests.sh`。

## 怎么改成你的

- **改页面上显示哪项数据**：各页绘制在 `main/boards/es3n28p-gauge/gauge/ui.cpp`、`vbpages.cpp`、`gt7themes.cpp`；数据定义在 `gauge/data.h`。
- **改 PID / 数据源**：OBD 轮询在 `gauge/obd.cpp`，CAN 广播解码在 `gauge/canbus.cpp`；新信号先用 CAN 监听录制标定再写解码。
- **开/改唤醒词**：默认关闭。改 `main/boards/es3n28p-gauge/config.json`（去掉 `CONFIG_WAKE_WORD_DISABLED=y` 并按手册 5.2 配置），重编后**必须重烧 assets 分区**。
- **改语音服务器**：`main/Kconfig.projbuild` 的 `CONFIG_OTA_URL`（默认上游小智官方地址），只需重编固件。
- **改天气默认城市**：`gauge/netfetch.cpp` 的 `kDefaultLat/kDefaultLon`（缺省北京），只需重编固件。
- **接自己的家里服务**：在 `netfetch.cpp` 取数填 `HomeSnapshot` 回填小智页，见手册「小智页」一节。

## 已知问题（实话实说）

- **本版实车待验**：听歌不误报、长按后台回话不切页、暖车静默完成、连随身 WiFi 不重启、熄火 10 分钟息屏、深度休眠唤醒、语音/轨迹等台架/主机测试验证过，尚未完成实车验证；上一版已在实车怠速验证 OBD/CAN/挡位/车门解码。已验与未验分开写，不打包票。
- **GPS 定位**：已实测定位成功（用星 13 颗，天线举到车顶/平放朝天后）；冷启动要等星历下载，天线须陶瓷面水平朝天固定，热启动与轨迹实车待验。时间不依赖定位，GPS 广播/网络任一有源即可对时。
- **启动偶发重启已根治（台架验）**：错峰构建 + 内存门控 + 失败退避重试不重启整机，冷启动 20 次零重启（台架验证）；联网激活崩溃防护、激活任务创建失败自重试、关上线叮咚声。实车长期使用仍待观察。
- **按键与数据可靠性**：按钮改边沿锁存去抖（20ms 短按不丢）；OBD 只认 ECM 应答防串模块；故障码快照失败保留旧码、60 秒新鲜度门；GPS 跳点/尖峰门控防里程虚增；熄火满 10 分钟强制息屏（CAN 帧不再无限推迟）。
- **R-03 串口问题搁置**：USB CDC 串口调试偶发异常，诊断页保留观测项；不影响上车使用，串口命令偶发无响应时重开串口/复位再试。
- **语音功能需联网**：对话、语音换页/查数据都依赖小智服务器与车载 WiFi（随身 WiFi 等），离线时只有仪表与本地报警可用；语音工具已接代码，未做完整实车验收。
- **家里卡未配置**：默认不显示任何家里数据；控制家里灯等功能**没有**实现，不要当成已实现功能。
- **无超级电容**：熄火后靠深度休眠省电（OBD 口常电时）；平均油耗等需行驶里程的项目，停车怠速时显示 `--` 是正常的。

## 常见问题

**这是开源的吗？**
源码公开，个人免费玩、自己改都行。仪表自有部分是非商业许可（PolyForm Noncommercial），商用（卖整机、套件、收费服务）要先联系作者同意；上游小智框架是 MIT。细节见文末「许可与致谢」。

**我的车不是逍客，能直接下载固件装吗？**
不能直接装。这个固件是给日产逍客 J11（2017 款 2.0L + CVT）实车开发的，要一块 ESP32-S3 屏幕板加 CAN 模块硬件、插 OBD 口用。别的车（比如大众 ID.7 这类电车）CAN 协议和数据完全不一样，装上也读不到数据；想用得按你的车重新适配协议，代码结构可以参考，欢迎提 issue 聊适配。

**同款逍客能用吗？**
J11 同平台车型大概率能读到标准 OBD 数据，但只在 2017 款 2.0L + CVT 上实车验过。读不到的数据一律显示 `--`，不会编假数据。

**要花多少钱？**
整套物料约 ¥135，清单见 [BOM](BOM.md)。

**觉得有用？**
点个 ⭐ Star 就是最大的支持，离 100 星目标还差得远，每一颗都算数。

## 打赏支持

如果这个项目对你有帮助，欢迎请作者喝杯咖啡（微信 / 支付宝，扫码即可，金额随意）：

<p>
  <img src="docs/donate-wechat.png" alt="微信打赏二维码" width="220">
  <img src="docs/donate-alipay.png" alt="支付宝打赏二维码" width="220">
</p>

## 许可与致谢

作者：**by：抖音搜索啊赛 / by: Douyin search Asai / rossi9380**（https://github.com/rossi9380）。仪表固件、页面、CAN/OBD、外壳与文档为作者自有工作，固件正常使用界面不显示署名。

双许可（详见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE)）：

- **仪表自有部分**（`main/boards/es3n28p-gauge/`、`case/`、`docs/`、README/MANUAL/BOM、仪表主机测试）：[PolyForm Noncommercial 1.0.0](LICENSE-PolyForm-Noncommercial)。个人/爱好/研究等非商业使用免费；**商业使用（卖整机、套件或收费服务）须事先取得作者（抖音搜索啊赛 / Douyin search Asai / rossi9380）书面同意**，商用授权联系 zft93809380@gmail.com，或走 GitHub / 本仓库 issue。再分发须保留版权与 Required Notice。
- **上游框架**：基于 [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)，上游代码保持原 [MIT](LICENSE-MIT) 许可，不受上面非商业条款影响。
- v2.5.5 及以前版本整体为 MIT，已取得副本的授权不可撤销；双许可自其后首个版本起生效。

GT3/Retro 主题版式参考 GT7 主题源码原值重绘。
