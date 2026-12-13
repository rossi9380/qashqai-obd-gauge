# 逍客 OBD 仪表 · 使用手册

作者：by：抖音搜索啊赛 · by: Douyin search Asai · rossi9380 ｜ 非商业许可，商用联系 zft93809380@gmail.com

> 面向拿到这个项目、想自己做一台的人：买什么、怎么接线、怎么编译烧录、每一页怎么用、WiFi 怎么配、故障码怎么清。
> [Manual (EN)](MANUAL_EN.md) · [README](README.md) · [物料清单](BOM.md) · [BOM (EN)](BOM_EN.md)

适用车型：2017 款日产逍客 J11（2.0L MR20DD + CVT，传统钥匙点火）。其他年份/配置的逍客、以及同平台车型（X-Trail T32 等）OBD 协议大体相同，但 CAN 监听解码表未必完全一致，上车前请先核对。

---

## 1. 买什么

按 [BOM.md](BOM.md) 买，14 项，实付约 ¥135.49（不含外壳打印费，约 ¥20–30）。核心三件：

- **ES3N28P 开发板**（ESP32-S3 N16R8，2.8 寸屏，带喇叭）——不要买成带触摸的版本，本项目不用触摸。
- **SN65HVD230 CAN 收发模块**——不要买成 TJA1050（3.3V 电平不对）。
- **ATGM336H GPS 模块 + 天线**——波特率 9600，天线要外置。

螺丝注意两点（**未验证合适，装机前自己核对**）：M3×18 螺丝头径 7mm，大于前面板沉孔 Ø6.0，装进去会凸出；M5×45 是扁平头 + 法兰螺母，不是蝶形螺丝。沉孔/螺丝不匹配时请自行换规格，不要硬拧。

**没有超级电容**：本项目电源无电容保持。熄火即断电；启动瞬间电压跌落可能让板子重启一次，属正常现象。

---

## 2. 接线

完整接线图见 [docs/接线图.md](docs/接线图.md)，两张图：

- **供电 + CAN**：OBD 口 16 号脚 +12V → 保险丝盒（2A）→ Mini560 → 板子 5V；OBD 4 号脚地线；6 号 CAN-H（绿）、14 号 CAN-L（蓝）→ SN65HVD230 → 板子 IO14/IO21。
- **外设**：GPS（TX→IO44、RX→IO43，3.3V/GND 走 IIC 口）、DS18B20（IO2 + 4.7kΩ 上拉）、12mm 换页按钮（IO3）。

接线前先断车电；烧固件插 USB 前先断车电。OBD 脚位（看 OBD-II 母口）：上排 1–8、下排 9–16，1 号脚在左上角，梯形口宽边朝上为正。万用表量 16 号对 4 号应约 12V。

装配步骤见 [docs/装配步骤.md](docs/装配步骤.md)，外壳见 [docs/外壳设计.md](docs/外壳设计.md) 与 `case/` 里的 STL。

---

## 3. 编译烧录

### 3.1 环境

- ESP-IDF **6.1**（[官方安装文档](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32s3/get-started/)）。不要用 5.x，也不要用 6.0。
- 首次构建会自动从 `components.espressif.com` 下载托管组件（约 755MB，按 `main/idf_component.yml` + `dependencies.lock` 锁定版本），需要联网；`managed_components/` 不随仓库发布。

### 3.2 下载方式（源码版 / Release 路线）

两种下载方式：① **预编译固件（推荐新手）**：到 [Releases](https://github.com/rossi9380/qashqai-obd-gauge/releases) 页下载 zip，解压出 `merged-binary.bin`（bootloader / 分区表 / ota_data / 应用 / assets 已合并成一个文件），一条命令烧到 `0x0`：`esptool.py --chip esp32s3 -p /dev/ttyACM0 write-flash 0x0 merged-binary.bin`。② **源码编译**：克隆仓库按 3.3 编译，产物 5 个 bin 按 3.4 地址表烧。

### 3.3 编译

```bash
source $IDF_PATH/export.sh
python3 scripts/build.py es3n28p-gauge
```

产物在 `build/`，共 5 个要烧的文件：`bootloader/bootloader.bin`、`partition_table/partition-table.bin`、`ota_data_initial.bin`、`xiaozhi.bin`（应用）、`generated_assets.bin`（语音模型 + 字体）。

### 3.4 烧录（5 个文件，assets 不能漏）

板子 Type-C 口，一键自动下载：

```bash
idf.py -p /dev/ttyACM0 flash
```

等价的手动写法（esptool）：

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 write-flash \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0xd000 build/ota_data_initial.bin \
  0x10000 build/xiaozhi.bin \
  0x810000 build/generated_assets.bin
```

**注意**：`generated_assets.bin`（assets 分区，0x810000）必须烧，否则唤醒词没有模型可用（语音唤醒静默失效，长按唤醒仍可用）。`idf.py flash` 默认会烧它；手动写 flash 时不要漏。

### 3.5 主机测试（不需要板子）

```bash
bash tests/run_tests.sh
```

跑的是仪表逻辑的宿主机测试（DTC 表、GPS、字体、自检等），不代替实车验证。

---

## 4. 每一页怎么用

换页：按 12mm 换页按钮短按（12 页循环，含小智页与诊断页，响一声切页音）；或串口发 `PAGE n`（0–11）。
按钮三种按法（实体 12mm 按钮）：

- **短按**：下一页。
- **长按 1 秒**（按住 1–3 秒，松开那一下触发）：手动唤醒语音助手——先切到小智页再开始聆听；已在小智页则直接聆听并响一声。
- **长按 3 秒**（按住超过 3 秒）：按模式分两分支——CAN 监听模式下开关录制；正常模式且有故障码时清码（过三重保护 + 数据新鲜度检查）；无故障码时什么都不做。自检期间长按只退出自检。

| 页 | 名字 | 内容 |
|---|---|---|
| 0 | King 公路之王 | 主表：纯黑底，左侧长条信息列（车速/转速/水温/电压/负荷/油耗/点火/运行），右侧大圆转速表（0–8000，6 起红区），中央人物随转速变表情 |
| 1 | Moto 机车风 | 机车仪表风：转速扫弧 + 历史曲线（原样保留） |
| 2 | Arc 弧形 | 弧形转速带 + 数据格（油门踏板等） |
| 3 | Arc 弧形新页 | 粗琥珀弧带、顶栏时间 + 座舱温度、速度旁转速框、底栏电压/运行时间/平均油耗大字 |
| 4 | 转速页 | 大头像四表情随转速联动 + 转速/车速大字 |
| 5 | Health 健康 | 车辆健康状态卡片（原油量格已换为运行时间；氧传感器/空燃比等格读不到显 `--`） |
| 6 | GPS | 罗盘航向、GPS 车速、卫星数/信号、经纬度/海拔，底栏本趟里程/时间/平均油耗；无定位时显示 `--` |
| 7 | GT3 | GT 赛车风：顶部 20 个圆形点转速条（绿→黄→橙→红醒目配色），双括号弧联动转速，中央大车速，底部 6 格数据 |
| 8 | Retro | 复古风表盘 |
| 9 | 简表 | 六大格：车速/转速/水温/电压/负荷/进气温度，车速按档变色 |
| 10 | 小智 | 语音助手页（见第 5 节） |
| 11 | 诊断 | 系统状态、CAN/OBD/GPS 诊断信息（含 0x41F 挡位、0x454 原始帧、MIL 状态行） |

旧版 Circular / Radar 两页已删除，页序以本表为准；存量设备升级后保存的页号会自动迁移到新页序。

**开机自检**：通电后约 6 秒自检，当前页的数据从 0 扫到满格再落回真实值（指针扫 0→8000→回落）。自检期间不读数。

**真实数据铁律**：读不到的数据显示 `--`，绝不编假数据。ECU 没连上时所有 OBD 数据都是 `--`。

**报警**：暖车（启动 60 秒内转速 >3000）3 声一组；转速 >4000 时 4 声一组；水温 ≥110℃ 或电压 <12.2V / >15.5V 持续 3 秒时 2 声一组；同时只响一种，优先级转速 > 安全 > 暖车。新故障码只出字幕横幅，不响。

**夜间亮度**：按 GPS 时间判昼夜，夜间 80%、白天 100%。无 GPS 时间时默认白天亮度。

**熄火告别**：熄火后显示告别屏约 5 秒（本趟小结：里程/时长/平均油耗/最高水温），然后关屏。

---

## 5. 小智页（语音助手）

### 5.1 默认状态

- 默认唤醒词：**「你好小智」**。长按换页键 1 秒也可手动唤醒（不依赖唤醒模型）。
- 天气卡：走公开接口 Open-Meteo（无需密钥），城市由 GPS 定位；无 GPS 定位时用默认城市（见 5.3）。
- **家里卡默认显示「未配置」**：不连任何服务。想让它显示内容，自己接服务（见 5.4）。
- 顶栏显示小智在线/离线、车速、转速、日期；左栏大时间、星期、车内温度、日落时间。
- 语音工具（代码已接、需联网、未完整实车验收）：语音换页、查车辆数据、讲故障码、行程总结、记事、油耗账本、电瓶健康、设壁纸等。离线时这些都用不了，仪表本身不受影响。

### 5.2 换唤醒词

改 `main/boards/es3n28p-gauge/config.json` 里的 `sdkconfig_append`：

```json
"CONFIG_USE_CUSTOM_WAKE_WORD=y",
"CONFIG_CUSTOM_WAKE_WORD=\"ni hao xiao zhi\"",
"CONFIG_CUSTOM_WAKE_WORD_DISPLAY=\"你好小智\"",
```

- `CONFIG_CUSTOM_WAKE_WORD` 是拼音，空格分音节；`CONFIG_CUSTOM_WAKE_WORD_DISPLAY` 是唤醒后显示/播报的中文。
- 改完重新编译，**并重烧 `generated_assets.bin`**（唤醒模型打在这个文件里）。
- 也可以改回默认唤醒词：删掉上面三行，`CONFIG_SR_WN_WN9_NIHAOXIAOZHI_TTS` 保持 `y`；或彻底禁用语音唤醒：`CONFIG_WAKE_WORD_DISABLED=y`（长按唤醒仍可用）。

### 5.3 改默认城市/位置

天气默认位置在代码里有缺省值（无 GPS 定位时用）。改 `gauge/netfetch.cpp` 里的默认经纬度为你所在的城市，重新编译。城市名显示走公开的 reverse-geocode 接口（bigdatacloud，无需密钥）。

### 5.4 接自己的服务（家里卡）

家里卡的数据源在 `gauge_page_xiaozhi.cc` 与 `gauge/netfetch.cpp` 里，目前是占位：

1. 在 `netfetch.cpp` 的 `netfetchTask()` 里取你自己的服务数据，填 `HomeSnapshot`（字段见 `gauge_page_xiaozhi.h`：灯开/关数、室温、服务器状态），调 `xiaozhiPageSetHome(h)` 回填，卡片即显示三行数据；
2. 你的服务返回的字段不一样时，再改 `HomeSnapshot` 的字段与 `drawHomeCard()` 的行；
3. 服务器地址、账号、Token 一律不要写进代码里提交——放 NVS 或配置文件，仓库里只留占位符。

### 5.5 语音服务器

语音会话的服务器地址由 OTA 配置下发，默认是上游小智的官方地址（`main/Kconfig.projbuild` 里的 `CONFIG_OTA_URL`）。自建小智服务器的用户，按小智官方文档改这个地址；服务器账号另配，不要复用别人的配置。

---

## 6. 怎么改数据/改配置

| 想改什么 | 改哪里 | 重编范围 |
|---|---|---|
| 页面上显示哪项数据、布局 | `gauge/ui.cpp`（King/Moto/转速页/简表）、`gauge/vbpages.cpp`（Arc/Arc 新页/Health/GPS）、`gauge/gt7themes.cpp`（GT3/Retro）、`gauge/diagpage.cpp`（诊断页）；数据结构在 `gauge/data.h` | 只重编固件 |
| OBD PID / 轮询哪些数据 | `gauge/obd.cpp`（PID 列表与解码）；先确认你的车支持该 PID（诊断页 SUP 行），不支持的格子显 `--` 是正常的 | 只重编固件 |
| CAN 广播信号（挡位/车门等） | `gauge/canbus.cpp` 解码；新信号先用 `CANLISTEN` + `CANLOG` 录制标定再写 | 只重编固件 |
| 唤醒词 | `main/boards/es3n28p-gauge/config.json`（见 5.2） | 重编 + **重烧 assets 分区** |
| 语音服务器地址 | `main/Kconfig.projbuild` 的 `CONFIG_OTA_URL`（见 5.5） | 只重编固件 |
| 天气默认城市 | `gauge/netfetch.cpp` 的 `kDefaultLat/kDefaultLon`（见 5.3） | 只重编固件 |
| 家里卡数据源 | `gauge/netfetch.cpp` + `gauge_page_xiaozhi.h` 的 `HomeSnapshot`（见 5.4） | 只重编固件 |
| 字体/人物/猫图素材 | `gauge/font_cjk.h`、`gauge/font_cjk_gray4.h`、`gauge/assets.h`、`gauge/hud_faces.h`（生成文件，勿手工改数据区） | 只重编固件 |

判断口诀：唤醒模型在 assets 分区，所以只有换唤醒词（或上游语音模型/字体资源变化）才必须重烧 assets；其余改动重编固件、烧 `xiaozhi.bin` 即可（首次烧录仍须 5 个文件齐全）。

## 7. WiFi 怎么配

两种办法：

- **配网模式**：串口发 `WIFICFG`，板子开配网热点，手机连 `Xiaozhi-XXXX`，在配网页上选 WiFi、填密码，重启即连上。只记一个 WiFi，换网须重配。
- **串口直写**：串口发 `WIFISAVE <你的WiFi名> <密码>`，保存到 NVS，重启后自动连接。

WiFi 只用来联网（天气、语音、OTA）。不联网时仪表本身照常工作，只是小智页显示离线。

---

## 8. 清故障码

串口发 `CLEARDTC`。三重保护：

1. 仅车速 0 + 熄火通电（发动机不转）时开放，其他状态下拒绝执行；
2. 清前自动把故障码 + 冻结帧存进行车日志；
3. 执行后复读验证。

**警告**：清码 ≠ 修车；年检前别清（会重置就绪状态）。

---

## 9. 串口命令

用 USB-C 连电脑，115200 波特，串口发 `HELP` 看全部命令。常用：

| 命令 | 说明 |
|---|---|
| `PAGE n` | 换页（0–11，9=简表，10=小智） |
| `CANLISTEN` / `CANNORMAL` | 进/出 CAN 监听模式（只收不发） |
| `CANLOG` | 开始/停止录制（监听模式） |
| `CANEXPORT [名]` | 导出录制文件（空=最新） |
| `CANLS` / `CANSTATUS` | 列出录制文件 / 监听状态 |
| `CANMODE RAW\|DEC` | 原始帧 / 解码模式 |
| `CLEARDTC` | 清故障码（见第 8 节） |
| `SETBIRTHDAY <月> <日>` | 生日写入 NVS（如 `SETBIRTHDAY 1 1`；`0 0` 清除） |
| `GETBIRTHDAY` | 读取已保存的生日（只读） |
| `WIFICFG` / `WIFISAVE <SSID> <密码>` | 配网模式 / 保存 WiFi |
| `GPSSTAT` | GPS 接收统计（NMEA 句数/校验错/定位/卫星/时间） |
| `SHOT` | 导出当前帧缓冲截图（RGB565 320×240） |
| `FULLFLUSH` | 强制整屏刷新（诊断混页/黑块用） |
| `CLEANUP` | 手动清理存储 |
| `HELP` | 本列表 |

---

## 10. 已知问题与常见问题

已知问题（如实写，已验/未验分开）：

- **本版实车待验**：外部改版（King 长条纯黑、GT3 圆形点转速条、简表/GPS 新版式）已烧入读回一致、台架 SHOT 验证，但尚未完成实车路测联动；上一版已实车怠速验证 OBD 读数、CAN 监听、挡位（0x41F）与车门（0x454）解码、转向灯显示。
- **GPS 定位**：模块活、NMEA 在走，但天线必须移到壳外顶部、陶瓷面水平朝天，空旷处静置 5–10 分钟看用星数；天线在壳内/车内时可能一直无定位。仍不定再抓原始卫星信号并量天线馈电电压。
- **启动偶发重启**：开机数秒内偶发自动重启一到几次后稳定，未根治；等它稳住再看数据，不是板子坏了。
- **R-03 串口搁置**：USB CDC 串口调试偶发异常（诊断页有 USB 统计行可观测），不影响上车使用；串口无响应时重开串口或复位再试。
- **语音需联网且未完整实车验收**：唤醒/对话/语音换页/查数据/讲故障码等工具代码已接，但依赖小智服务器 + 车载 WiFi，未做完整实车验收，不打包票。离线时仪表与本地报警照常。
- **家里卡未配置**：默认显「未配置」，控制家里灯等功能没有实现。
- **平均油耗等显 `--`**：需行驶里程门控，停车怠速 0 km 时显 `--` 正常，跑起来才有数。

常见问题：

- **通电后全是 `--`**：OBD 没连上。检查 OBD 口是否插紧、6/14 号脚 CAN 线是否接对、点火是否打开（ACC 不够，要 ON 挡）。
- **GPS 只有卫星数、无定位**：天线移到壳外顶部、陶瓷面水平朝天，空旷处静置 5–10 分钟；室内/壳内收不到星是正常的。GPS 波特率 9600，改错会一句 NMEA 都收不到（`GPSSTAT` 看句数，`GPSRAW` 看原始句）。
- **唤醒词没反应**：先确认 `generated_assets.bin` 烧了（0x810000）；再确认 WiFi 已连（小智页顶栏显示在线）。长按 1 秒手动唤醒不依赖唤醒模型，可先用它确认语音通路。
- **启动瞬间重启一次**：启动电机拉低电压所致，无电容保持，属正常现象；着车后应稳定。
- **屏上残留/偏淡**：先发 `FULLFLUSH` 强制刷新；仍有问题请拍照对照 `docs/screenshots/` 的回归帧确认是显示问题还是数据问题。
- **表盘上那只猫的鼻涕泡**：通电未启动时人物打瞌睡、鼻涕泡随呼吸涨缩，这是故意留的彩蛋，不是显示故障；转速一上来它就醒了。
- **烧录后串口无输出**：板子 Type-C 口是 USB CDC 串口；确认驱动已装、波特率 115200；重开串口仍无输出时按一下复位键（黑色 RESET 键，USB-C 左侧）。

---

## 附：文档一览

| 文件 | 内容 |
|---|---|
| [README](README.md) | 项目介绍、主题画廊、编译步骤 |
| [BOM.md](BOM.md) | 物料清单（中文，14 项） |
| [docs/接线图.md](docs/接线图.md) | 接线图 + 两张 PNG |
| [docs/装配步骤.md](docs/装配步骤.md) | 装配顺序 |
| [docs/试机步骤.md](docs/试机步骤.md) | 台架试机步骤 |
| [docs/外壳设计.md](docs/外壳设计.md) | 外壳三件式设计 |
| [docs/UI定版规格.md](docs/UI定版规格.md) | 各页 UI 定版规格 |
| [docs/车载小智功能清单.md](docs/车载小智功能清单.md) | 功能清单（含二期规划） |
| [docs/实现清单-v1.0.md](docs/实现清单-v1.0.md) | 一期实现清单 |
| [docs/待下单核对表.md](docs/待下单核对表.md) | 下单前核对表 |

---

## 作者与许可

作者：**by：抖音搜索啊赛 / by: Douyin search Asai / rossi9380**（https://github.com/rossi9380）。仪表自有部分（固件、页面、CAN/OBD、外壳、文档、截图）为 PolyForm Noncommercial 1.0.0：非商业使用免费，商业使用须事先取得作者书面同意（GitHub 或本仓库 issue）。上游 xiaozhi-esp32 框架保持原 MIT 许可。详见仓库根目录 `LICENSE`、`LICENSE-PolyForm-Noncommercial`、`LICENSE-MIT` 与 `NOTICE`。v2.5.5 及以前版本整体为 MIT、不可撤销。
