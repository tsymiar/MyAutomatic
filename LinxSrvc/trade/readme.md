---
title: 双均线交易系统（MyAutomatic / trade）
---

<!-- markdownlint-disable MD043 -->

多周期双均线量化交易系统。行情 → 策略 → 风控 → **交易网关** → 券商/仿真盘。
交易层是**插件式、券商无关**的：接入任何券商仿真盘只需改配置，无需改 Python 代码。

```text
行情网关 ──> 策略引擎 ──> 风控引擎 ──> TradeAPI 交易网关 ──> 券商仿真盘 / 实盘
 (Tushare)   (多周期MA)   (仓位/止损)   (可插拔, 4种实现)      (本地/QMT/CTP/REST)
                               │
                               └──> Rich 监控面板
```

## 快速开始

```bash
pip install -r requirements.txt          # 基础依赖
python dual_ma_strategy.py               # 用 strategy.yaml 启动，Ctrl+C 停止
```

默认 `broker: simulated`（本地撮合仿真盘），零外部依赖即可跑通全链路。

> 注意：本环境实测未安装 `yaml/pandas/numpy/requests/websocket/rich` 等依赖，运行前请先 pip 安装。

## 接入券商仿真盘（核心）

唯一的改动点是 `strategy.yaml` 的 `account.broker` 及其对应配置段。支持四类：

| broker 值 | 实现类 | 说明 | 依赖 |
| :-- | :-- | :-- | :-- |
| `simulated` | `SimulatedTradeAPI` | 本地撮合仿真盘，含 T+1/涨跌停/整手/费率，默认推荐 | 无 |
| `qmt` | `QMTTradeAPI` | QMT/miniQMT xtquant 本地 API | xtquant + miniQMT 客户端 |
| `ctp` | `CTPTradeAPI` | SimNow CTP 期货仿真（WebSocket 网关转发） | CTP 网关 |
| `rest` / 券商名 | `BrokerRESTAPI` | 通用 REST 网关，端点与字段全配置化 | 券商 HTTP 接口 |

切换只需改一行：

```yaml
account:
  broker: qmt          # simulated / qmt / ctp / rest / 券商别名
```

### 1. 本地撮合仿真盘（simulated）

无需任何外部服务。可调参数：

```yaml
account:
  broker: simulated
  initial_cash: 1000000.0      # 初始资金
  commission_rate: 0.0003      # 佣金(万三)
  stamp_duty_rate: 0.001       # 印花税(卖出千一)
  min_lot: 100                 # 最小手数
  t_plus_1: true               # T+1
  price_limit_pct: 0.10        # 涨跌停幅度
```

### 2. QMT / miniQMT（qmt）

A股仿真/实盘最常用。前提：安装券商提供的 xtquant 包、启动 miniQMT 并登录仿真账号。

```yaml
account:
  broker: qmt
  qmt:
    userdata_path: "D:/QMT/userdata_mini"  # miniQMT 用户数据目录
    session_id: 123456                     # 会话号，多脚本并行必须各不相同
    account_id: "1000000365"               # 资金账号(仿真填仿真账号)
    # STOCK/CREDIT/HUGANGTONG/SHENGANGTONG
    account_type: "STOCK"
    price_type: "FIX_PRICE"                # FIX_PRICE/LATEST_PRICE/MARKET_PRICE
    strategy_name: "dual_ma"
```

未安装 xtquant 或连接失败时，`connect()` 返回 `False` 并打印提示，不会导致程序崩溃。

### 3. SimNow CTP 期货仿真（ctp）

CTP 前置是 `tcp://`，实现会自动转成 `ws://` 走 WebSocket 网关；登录需等待真实回执。

```yaml
account:
  broker: ctp
  trade_server: "tcp://180.168.146.187:10130"
  app_id: "simnow_client_test"
  auth_code: "000000"
  broker_id: "9999"
  user_id: "your_id"
  password: "your_pwd"
  connect_timeout: 10
```

> CTP 标的是期货合约，与配置中的 A股股票代码（`601398.SH`）不匹配，仅适合期货仿真。

### 4. 通用 REST 网关（rest / 券商名）

券商提供 HTTP 交易接口时，全部端点与字段在 YAML 里映射，无需改代码。

```yaml
account:
  broker: rest                 # 或任意券商别名，如 guotai
  rest:
    base_url: "https://api.xxx.com"
    timeout: 10
    endpoints:                 # 各端点路径
      login: "/auth/login"
      place_order: "/order/place"
      cancel_order: "/order/cancel"
      positions: "/account/positions"
      account_info: "/account/info"
    methods: {login: POST, place_order: POST, cancel_order: POST,
              positions: GET, account_info: GET}
    headers: {"X-API-Key": "..."}
    auth:
      body: {uid: "{user_id}", pwd: "{password}"}
      # 占位符: {user_id}/{password}/{app_id}/{auth_code}
      success_code: 0
      token_path: "data.access_token"              # 支持 a.b 嵌套路径
      token_header: "Authorization"
      token_prefix: "Bearer "
    response:
      success_code: "ret_code"
      order_id: "data.entrust_no"
      data: "data"
    fields:                    # 下单请求字段映射
      symbol: "code"
      price: "price"
      quantity: "qty"
      side: "side"
      side_values: {buy: "B", sell: "S"}
      order_type: "order_type"
      order_type_value: "LIMIT"
    positions: {symbol: "code", quantity: "qty", value: "val"}
    account: {total_assets: "asset", available_cash: "cash"}
```

**新增券商**：在 `account.brokers` 下加一段预设，把 `broker` 改成该名字即可。
预设会逐层覆盖通用 `rest` 配置；未在 `brokers` 中声明的名字会直接使用通用
`rest` 配置（仅打印告警，不报错）。

```yaml
account:
  broker: guotai
  brokers:
    guotai:
      base_url: "https://sim.gtja.com"
      auth:
        body: {account: "{user_id}", pwd: "{password}"}
        token_path: "data.access_token"
      fields:
        symbol: "code"
        side_values: {buy: "1", sell: "2"}
      response:
        order_id: "data.entrust_no"
        success_code: "ret_code"
    htsc:                        # 华泰（向后兼容，等价原 HTSCAPI）
      base_url: "https://api.htsc.com"
    citic:                       # 中信示例模板
      base_url: "https://sim.citic.com"
```

> `brokers` 中的地址/字段名是**结构模板**，实际值按券商仿真盘接口文档填写。

## 账户字段映射

券商返回的字段通过 `account.account_fields` 映射到系统内部标准名，供风控和仓位计算统一读取：

```yaml
account:
  account_fields:
    total_assets: "total_assets"       # 左=内部标准名，右=券商字段名
    available_cash: "available_cash"
    position_qty: "quantity"
    position_value: "value"
```

主循环每轮调用 `_sync_account()` 把网关的资金/持仓同步到本地 `Account`，
确保 `RiskManager` 和仓位计算基于真实账户数据。

## 代码结构

| 模块 | 类 | 职责 |
| :-- | :-- | :-- |
| 数据模型 | `Account` / `Order` / `Signal` | 账户、订单、信号结构 |
| 行情网关 | `MarketDataAPI` / `TushareAPI` | 实时/历史行情 |
| 交易网关 | `TradeAPI`（抽象基类） | 连接/下单/撤单/持仓/账户 5 个契约方法 |
| 交易实现 | `SimulatedTradeAPI` / `QMTTradeAPI` | 本地撮合 / QMT 接入 |
| 交易实现 | `CTPTradeAPI` / `BrokerRESTAPI` / `HTSCAPI` | CTP / REST / 华泰 |
| 分析引擎 | `MultiTimeframeAnalyzer` | MA/RSI/MACD/ATR/KDJ 多周期共振 |
| 风控 | `RiskManager` | 仓位/杠杆/止损/黑名单/T+1 |
| 策略核心 | `EnhancedDualMAStrategy` | 主循环、信号生成、下单、账户同步 |
| 回测 | `BacktestEngine` / `DualMABacktestStrategy` | backtrader 回测 |
| 其他 | `AsyncDataUpdater` / `DerivativesEngine` | 异步行情、期权 Greeks |
| 其他 | `Predictor` / `Dashboard` | LSTM 预测、可视化 |

`TradeAPI` 的 5 个契约方法：`connect` / `place_order` / `cancel_order` /
`get_positions` / `get_account_info`。

`EnhancedDualMAStrategy._create_trade_api()` 是交易网关工厂：`broker` 值决定实例化哪个实现。

## 依赖

见 `requirements.txt`。可选组件：

- `talib` — 技术指标（未安装时部分指标降级）
- `backtrader` — 回测（未安装时回测模块不可用）
- `xtquant` — QMT 网关（券商渠道安装，无法 pip 直装）
- `vnpy` — CTP 底层（若不用 WebSocket 网关方案）

## 说明

- 策略标的是 A股股票（`601398.SH`、`000001.SZ`），仿真盘选择建议：优先 `simulated` 或 `qmt`。
- `simulation: true` 表示仿真；改 `false` 前请确认券商接口与真实资金风险。
- 语法自检：`python -m py_compile dual_ma_strategy.py`，启动：
  `python dual_ma_strategy.py`。
