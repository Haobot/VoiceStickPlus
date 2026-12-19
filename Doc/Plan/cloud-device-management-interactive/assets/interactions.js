(function () {
  'use strict';

  var css = getComputedStyle(document.documentElement);
  function token(name) { return css.getPropertyValue(name).trim(); }

  if (window.mermaid) {
    window.mermaid.initialize({
      startOnLoad: true,
      theme: 'neutral',
      securityLevel: 'loose',
      fontFamily: token('--font'),
      flowchart: { useMaxWidth: true, htmlLabels: true, curve: 'basis' },
      sequence: { useMaxWidth: true, wrap: true },
      themeVariables: {
        primaryColor: token('--accent-soft'),
        primaryTextColor: token('--ink'),
        primaryBorderColor: token('--accent'),
        lineColor: token('--accent2'),
        secondaryColor: token('--accent2-soft'),
        tertiaryColor: token('--bg'),
        background: token('--bg2'),
        mainBkg: token('--accent-soft'),
        secondBkg: token('--accent2-soft'),
        textColor: token('--ink'),
        labelTextColor: token('--ink'),
        actorBkg: token('--bg2'),
        actorBorder: token('--accent'),
        actorTextColor: token('--ink'),
        signalColor: token('--accent2'),
        signalTextColor: token('--ink'),
        noteBkgColor: token('--warning-soft'),
        noteTextColor: token('--ink'),
        fontSize: '14px'
      }
    });
  }

  function byId(id) { return document.getElementById(id); }
  function escapeHtml(value) {
    return String(value).replace(/[&<>'"]/g, function (char) {
      return { '&': '&amp;', '<': '&lt;', '>': '&gt;', "'": '&#39;', '"': '&quot;' }[char];
    });
  }
  function setText(id, value) { byId(id).textContent = value; }

  var components = [
    {
      id: 'device', index: '01', name: 'StickS3 / 小米遥控器', kicker: 'DEVICE FACTS',
      description: '设备只负责产生硬件事实和本地活动，不承担云端状态机，也不需要为后台直接修改固件。',
      input: '按键、音频链路、BLE 连接、电量和固件运行状态',
      output: 'device_info、battery_status、连接与局部状态事件',
      why: '保持硬件职责简单，同时让两类输入设备复用同一套云端管理模型。'
    },
    {
      id: 'desktop', index: '02', name: '桌面端 Cloud Connector', kicker: 'TRUSTED SOURCE',
      description: '把双端协调器中的设备事实整理成统一快照，是设备协议与云端协议之间的边界。',
      input: 'BLE 状态、版本、电量、连接状态、协调器活动',
      output: '心跳快照、即时活动、断线后的去重重发',
      why: '屏蔽 StickS3 与小米遥控器差异，确保固件零云端侵入。'
    },
    {
      id: 'gateway', index: '03', name: 'WSS 接入网关', kicker: 'SECURE INGEST',
      description: '维护长连接并执行安装实例认证、设备绑定校验、协议检查与限流。',
      input: '桌面端 WSS 心跳、状态变化、活动事件',
      output: 'Kafka 消息；持久化成功后向桌面端返回 ACK',
      why: '把不可预测的桌面网络与内部服务隔离，避免业务服务直接承受连接峰值。'
    },
    {
      id: 'processor', index: '04', name: 'Kafka + 状态处理服务', kicker: 'RELIABLE PIPELINE',
      description: 'Kafka 负责削峰和重放，消费者负责去重、序列检查以及按数据形态分流。',
      input: '至少一次投递的状态与活动消息',
      output: '当前状态、缓存更新、活动日志、历史采样点',
      why: '服务重启或集中重连时仍能恢复，不让接入峰值直接压垮数据库。'
    },
    {
      id: 'storage', index: '05', name: 'PostgreSQL / Redis / ClickHouse', kicker: 'DATA RESPONSIBILITY',
      description: '不同数据库只承担自己擅长的部分，避免用一张大表同时解决实时、权限和历史分析。',
      input: '标准化当前快照、活动事件和状态变化点',
      output: '设备档案、实时状态、热点详情、趋势和长时间线',
      why: 'PostgreSQL 保证事实一致，Redis 加速热点，ClickHouse 承担高吞吐历史查询。'
    },
    {
      id: 'console', index: '06', name: '查询 API / SSE / Vue 后台', kicker: 'USER EXPERIENCE',
      description: 'REST 快照让首屏完整，SSE 只推送变化；所有读取都执行租户与设备组权限。',
      input: '管理员筛选、排序、分页和详情查询',
      output: '设备列表、详情、趋势、时间线和授权导出',
      why: '兼顾小于 2 秒的页面体验与实时性，同时避免全量表格频繁刷新。'
    }
  ];

  function selectComponent(id) {
    var item = components.find(function (component) { return component.id === id; });
    if (!item) return;
    document.querySelectorAll('.component-btn').forEach(function (button) {
      var active = button.dataset.component === id;
      button.classList.toggle('active', active);
      button.setAttribute('aria-pressed', String(active));
    });
    setText('component-kicker', item.kicker + ' · ' + item.index);
    setText('component-title', item.name);
    setText('component-description', item.description);
    setText('component-input', item.input);
    setText('component-output', item.output);
    setText('component-why', item.why);
  }

  byId('component-list').innerHTML = components.map(function (item) {
    return '<button class="component-btn" type="button" data-component="' + item.id + '" aria-pressed="false"><span class="component-index">' + item.index + '</span><strong>' + escapeHtml(item.name) + '</strong><span class="component-arrow">查看职责 →</span></button>';
  }).join('');
  byId('component-list').addEventListener('click', function (event) {
    var button = event.target.closest('[data-component]');
    if (button) selectComponent(button.dataset.component);
  });
  selectComponent('desktop');

  var flows = [
    {
      id: 'heartbeat', name: '状态心跳', diagram: 'flow-diagram-heartbeat',
      steps: [
        { title: '形成设备快照', owner: '桌面协调器', text: '协调器汇总 BLE 连接、版本、电量和当前交互状态。云端信任的是这份统一快照，而不是分别理解两种设备协议。' },
        { title: '发送周期心跳', owner: 'Cloud Connector', text: '每 10 秒发送轻量快照；连接、版本或电量发生变化时不必等待周期，立即发送。电量同时携带真实 source_timestamp。' },
        { title: '认证并可靠接收', owner: 'WSS 接入网关 + Kafka', text: '网关验证安装实例与设备绑定，将消息写入 Kafka 后才 ACK。ACK 的含义是云端已可靠接收，不是浏览器已经展示。' },
        { title: '去重并更新当前状态', owner: '状态处理服务', text: '消费者按 event_id 去重并检查 snapshot_seq，更新 PostgreSQL 当前状态与 Redis 热点；历史表只记录变化或周期基准点。' },
        { title: '后台看到变化', owner: '查询 API + SSE + Vue', text: '首屏通过 REST 读取完整列表，后续 SSE 仅更新发生变化的设备行。端到端 P99 延迟预算不超过 30 秒。' }
      ]
    },
    {
      id: 'activity', name: '活动上报', diagram: 'flow-diagram-activity',
      steps: [
        { title: '产生白名单活动', owner: '桌面协调器', text: '语音输入完成、OTA、连接变化和错误等事件进入活动目录。识别文本、音频和注入内容不属于活动概要。' },
        { title: '生成去重身份', owner: 'Cloud Connector', text: 'Connector 生成 event_id、occurred_at 和脱敏 summary，随后立即上报，不等待下一次心跳。' },
        { title: '分流两类写入', owner: '状态处理服务', text: 'PostgreSQL 只更新列表需要的“最近活动”；ClickHouse 追加完整活动，供详情时间线和长期检索。' },
        { title: '更新最近活动', owner: 'SSE 实时推送', text: '在线列表立即看到活动类型与概要，不必刷新整页，也不会收到无权限设备的事件。' },
        { title: '读取完整时间线', owner: '详情页 + ClickHouse', text: '用户进入详情后按时间和类型游标翻页，分别查看发生时间与云端接收时间。' }
      ]
    },
    {
      id: 'query', name: '管理查询', diagram: 'flow-diagram-query',
      steps: [
        { title: '提交查询意图', owner: '管理员 + Vue', text: '搜索、筛选、排序和游标分页都在服务端执行，浏览器不下载十万台设备再本地过滤。' },
        { title: '附加权限边界', owner: '查询 API', text: 'API 根据身份强制添加 tenant_id 和设备组条件，不能依靠前端隐藏按钮实现权限。' },
        { title: '读取热点与事实', owner: 'Redis + PostgreSQL', text: '热点详情优先读缓存，未命中或缓存故障回退 PostgreSQL。列表使用索引和游标，避免深页 offset。' },
        { title: '返回首屏快照', owner: 'REST API', text: '常用列表与详情 API 的 P95 目标小于 500ms，为页面 P95 小于 2 秒留出渲染余量。' },
        { title: '订阅增量变化', owner: 'SSE 推送服务', text: '首屏完成后只接收当前权限范围内的变化行；SSE 断线则降级为 15 秒轮询。' }
      ]
    },
    {
      id: 'recovery', name: '断线恢复', diagram: 'flow-diagram-recovery',
      steps: [
        { title: '识别网络中断', owner: 'Cloud Connector', text: '云端不可用不影响本地语音输入。Connector 停止无效发送并保留恢复所需的最小元数据。' },
        { title: '有界本地暂存', owner: 'Cloud Connector', text: '周期心跳只保留最新快照，活动进入有界队列。不会累积每一次旧心跳，也不会缓存音频或识别文本。' },
        { title: '错峰重新连接', owner: '桌面端 + 接入网关', text: '指数退避加随机抖动避免大量桌面端同时重连，重连后重新完成实例认证和设备绑定校验。' },
        { title: '使用原 ID 重发', owner: 'Cloud Connector', text: '最新快照先恢复当前状态，再以原 event_id 重发未 ACK 活动，保证重试不会创造新的事件身份。' },
        { title: '消费端最终去重', owner: 'Kafka + 状态处理服务', text: '链路采用至少一次投递，因此重复是正常情况。消费端以 event_id 去重，保证已 ACK 活动不丢且不重复出现。' }
      ]
    }
  ];
  var activeFlow = flows[0];
  var activeStep = 0;
  var playTimer = null;

  function stopFlow() {
    if (playTimer) window.clearInterval(playTimer);
    playTimer = null;
    setText('flow-play', '播放');
    byId('flow-play').setAttribute('aria-pressed', 'false');
  }
  function renderFlowStep() {
    var steps = activeFlow.steps;
    activeStep = Math.max(0, Math.min(activeStep, steps.length - 1));
    setText('flow-count', (activeStep + 1) + ' / ' + steps.length);
    byId('flow-steps').innerHTML = steps.map(function (step, index) {
      var state = index === activeStep ? ' active' : (index < activeStep ? ' done' : '');
      return '<li><button class="flow-step' + state + '" type="button" data-step="' + index + '"><span class="step-number">' + (index + 1) + '</span><span><span class="step-title">' + escapeHtml(step.title) + '</span><span class="step-owner">' + escapeHtml(step.owner) + '</span></span></button></li>';
    }).join('');
    var current = steps[activeStep];
    byId('flow-explain').innerHTML = '<strong>' + escapeHtml(current.owner) + '</strong><p>' + escapeHtml(current.text) + '</p>';
  }
  function selectFlow(id) {
    stopFlow();
    activeFlow = flows.find(function (flow) { return flow.id === id; }) || flows[0];
    activeStep = 0;
    document.querySelectorAll('#flow-tabs .tab').forEach(function (button) {
      var active = button.dataset.flow === activeFlow.id;
      button.classList.toggle('active', active);
      button.setAttribute('aria-selected', String(active));
    });
    document.querySelectorAll('.flow-figure').forEach(function (figure) { figure.hidden = figure.id !== activeFlow.diagram; });
    renderFlowStep();
  }

  byId('flow-tabs').innerHTML = flows.map(function (flow, index) {
    return '<button class="tab' + (index === 0 ? ' active' : '') + '" type="button" role="tab" data-flow="' + flow.id + '" aria-selected="' + (index === 0) + '">' + escapeHtml(flow.name) + '</button>';
  }).join('');
  byId('flow-tabs').addEventListener('click', function (event) {
    var button = event.target.closest('[data-flow]');
    if (button) selectFlow(button.dataset.flow);
  });
  byId('flow-steps').addEventListener('click', function (event) {
    var button = event.target.closest('[data-step]');
    if (!button) return;
    stopFlow();
    activeStep = Number(button.dataset.step);
    renderFlowStep();
  });
  byId('flow-prev').addEventListener('click', function () { stopFlow(); activeStep -= 1; renderFlowStep(); });
  byId('flow-next').addEventListener('click', function () { stopFlow(); activeStep = (activeStep + 1) % activeFlow.steps.length; renderFlowStep(); });
  byId('flow-play').addEventListener('click', function () {
    if (playTimer) { stopFlow(); return; }
    setText('flow-play', '暂停');
    byId('flow-play').setAttribute('aria-pressed', 'true');
    playTimer = window.setInterval(function () {
      activeStep = (activeStep + 1) % activeFlow.steps.length;
      renderFlowStep();
    }, 1600);
  });
  selectFlow('heartbeat');

  var now = Date.now();
  function minutesAgo(minutes) { return now - minutes * 60000; }
  var devices = [
    { id: 'VS-A102', name: '设计部主用设备', type: 'StickS3', hardware: 'M5Stack StickS3', status: 'online', version: '2.4.10', app: '2.4.10', protocol: '1', battery: 87, charging: false, activityAt: minutesAgo(2), activity: '语音输入完成', activityType: 'voice_input_completed', group: '设计部', coordinator: '空闲', enrolled: '2026-11-08' },
    { id: 'RC-A207', name: '会议室遥控器', type: 'Xiaomi RC', hardware: '小米蓝牙遥控器 2 Pro', status: 'online', version: '固件零改动', app: '2.4.10', protocol: 'ATVV', battery: 64, charging: false, activityAt: minutesAgo(8), activity: '设备已连接', activityType: 'connected', group: '会议室', coordinator: '空闲', enrolled: '2026-11-12' },
    { id: 'VS-B316', name: '测试组 OTA 设备', type: 'StickS3', hardware: 'M5Stack StickS3', status: 'online', version: '2.4.9', app: '2.4.10', protocol: '1', battery: 42, charging: true, activityAt: minutesAgo(13), activity: '固件升级完成', activityType: 'ota_completed', group: '测试组', coordinator: '空闲', enrolled: '2026-10-21' },
    { id: 'VS-C084', name: '临时演示设备', type: 'StickS3', hardware: 'M5Stack StickS3', status: 'disconnected', version: '2.4.10', app: '2.4.10', protocol: '1', battery: 31, charging: false, activityAt: minutesAgo(27), activity: '设备已断开', activityType: 'disconnected', group: '演示组', coordinator: '设备断开', enrolled: '2026-12-01' },
    { id: 'RC-D512', name: '编辑部备用遥控', type: 'Xiaomi RC', hardware: '小米蓝牙遥控器 2 Pro', status: 'unreachable', version: '固件零改动', app: '2.4.9', protocol: 'ATVV', battery: null, charging: null, activityAt: minutesAgo(76), activity: '语音识别失败', activityType: 'voice_input_failed', group: '编辑部', coordinator: '未知', enrolled: '2026-09-16' },
    { id: 'VS-E901', name: '研发个人设备', type: 'StickS3', hardware: 'M5Stack StickS3', status: 'online', version: '2.4.10', app: '2.4.10', protocol: '1', battery: 93, charging: false, activityAt: minutesAgo(41), activity: '设置已更新', activityType: 'settings_changed', group: '研发部', coordinator: '空闲', enrolled: '2026-08-30' },
    { id: 'VS-F118', name: '旧版回归设备', type: 'StickS3', hardware: 'M5Stack StickS3', status: 'online', version: '2.3.9', app: '2.4.8', protocol: '1', battery: 18, charging: false, activityAt: minutesAgo(56), activity: '低电量状态', activityType: 'device_error', group: '测试组', coordinator: '空闲', enrolled: '2026-07-19' },
    { id: 'RC-G442', name: '直播间遥控器', type: 'Xiaomi RC', hardware: '小米蓝牙遥控器 2 Pro', status: 'online', version: '固件零改动', app: '2.4.10', protocol: 'ATVV', battery: 76, charging: false, activityAt: minutesAgo(19), activity: '语音输入开始', activityType: 'voice_input_started', group: '直播间', coordinator: '录音中', enrolled: '2026-11-28' },
    { id: 'VS-H620', name: '停用资产样例', type: 'StickS3', hardware: 'M5Stack StickS3', status: 'disabled', version: '2.4.8', app: '2.4.8', protocol: '1', battery: null, charging: null, activityAt: minutesAgo(1600), activity: '设备已停用', activityType: 'settings_changed', group: '资产库', coordinator: '已停用', enrolled: '2026-06-11' },
    { id: 'VS-J225', name: '产品体验设备', type: 'StickS3', hardware: 'M5Stack StickS3', status: 'online', version: '2.4.10', app: '2.4.10', protocol: '1', battery: 55, charging: true, activityAt: minutesAgo(33), activity: '语音输入完成', activityType: 'voice_input_completed', group: '产品部', coordinator: '空闲', enrolled: '2026-12-03' },
    { id: 'RC-K057', name: '前台公用遥控', type: 'Xiaomi RC', hardware: '小米蓝牙遥控器 2 Pro', status: 'disconnected', version: '固件零改动', app: '2.4.10', protocol: 'ATVV', battery: 48, charging: false, activityAt: minutesAgo(94), activity: '设备已断开', activityType: 'disconnected', group: '前台', coordinator: '设备断开', enrolled: '2026-10-02' },
    { id: 'VS-L830', name: '音频回归专用', type: 'StickS3', hardware: 'M5Stack StickS3', status: 'unreachable', version: '2.4.10', app: '2.4.10', protocol: '1', battery: 69, charging: false, activityAt: minutesAgo(145), activity: '网关心跳超时', activityType: 'device_error', group: '测试组', coordinator: '未知', enrolled: '2026-09-27' }
  ];
  var statusMap = {
    online: { label: '在线', cls: 'tag-teal' },
    disconnected: { label: '设备断开', cls: 'tag-warning' },
    unreachable: { label: '网关失联', cls: 'tag-danger' },
    disabled: { label: '已停用', cls: '' }
  };
  var deviceState = { page: 1, pageSize: 5, sort: 'activityAt', direction: 'desc', selected: null, range: '24h' };

  function filteredDevices() {
    var query = byId('device-search').value.trim().toLowerCase();
    var status = byId('status-filter').value;
    var type = byId('type-filter').value;
    return devices.filter(function (device) {
      return (!query || (device.id + ' ' + device.name).toLowerCase().indexOf(query) >= 0) && (status === 'all' || device.status === status) && (type === 'all' || device.type === type);
    }).sort(function (a, b) {
      var key = deviceState.sort;
      var av = a[key];
      var bv = b[key];
      if (key === 'version') {
        av = a.version === '固件零改动' ? [0] : a.version.split('.').map(Number);
        bv = b.version === '固件零改动' ? [0] : b.version.split('.').map(Number);
        for (var i = 0; i < 3; i += 1) {
          var diff = (av[i] || 0) - (bv[i] || 0);
          if (diff) return deviceState.direction === 'asc' ? diff : -diff;
        }
        return 0;
      }
      if (av === null) return 1;
      if (bv === null) return -1;
      var result = av < bv ? -1 : (av > bv ? 1 : 0);
      return deviceState.direction === 'asc' ? result : -result;
    });
  }
  function formatRelative(timestamp) {
    var minutes = Math.max(0, Math.round((now - timestamp) / 60000));
    if (minutes < 1) return '刚刚';
    if (minutes < 60) return minutes + ' 分钟前';
    if (minutes < 1440) return Math.round(minutes / 60) + ' 小时前';
    return Math.round(minutes / 1440) + ' 天前';
  }
  function absoluteTime(timestamp) { return new Date(timestamp).toLocaleString('zh-CN', { hour12: false }); }
  function statusTag(status) {
    var item = statusMap[status];
    return '<span class="tag ' + item.cls + '">' + item.label + '</span>';
  }
  function batteryHtml(value, charging) {
    if (value === null) return '<span class="tag">未知</span>';
    return '<span class="battery"><span>' + value + '%' + (charging ? ' · 充电中' : '') + '</span><span class="battery-track" aria-hidden="true"><span class="battery-fill" style="width:' + value + '%"></span></span></span>';
  }
  function renderDevices() {
    var filtered = filteredDevices();
    var pages = Math.max(1, Math.ceil(filtered.length / deviceState.pageSize));
    deviceState.page = Math.min(deviceState.page, pages);
    var start = (deviceState.page - 1) * deviceState.pageSize;
    var rows = filtered.slice(start, start + deviceState.pageSize);
    byId('device-rows').innerHTML = rows.map(function (device) {
      return '<tr tabindex="0" data-device="' + device.id + '" aria-label="查看 ' + device.id + ' 详情"><td><span class="device-id">' + device.id + '</span><span class="device-name">' + escapeHtml(device.name) + '</span></td><td>' + statusTag(device.status) + '</td><td><span class="mono">' + escapeHtml(device.version) + '</span><span class="device-name">App ' + device.app + '</span></td><td>' + batteryHtml(device.battery, device.charging) + '</td><td><span title="' + absoluteTime(device.activityAt) + '">' + formatRelative(device.activityAt) + '</span></td><td>' + escapeHtml(device.activity) + '</td><td><button class="btn btn-small" type="button" data-detail="' + device.id + '">查看详情</button></td></tr>';
    }).join('');
    byId('device-empty').hidden = filtered.length !== 0;
    setText('pagination-info', '共 ' + filtered.length + ' 台 · 第 ' + deviceState.page + ' / ' + pages + ' 页 · 每页 ' + deviceState.pageSize + ' 条');
    byId('page-prev').disabled = deviceState.page <= 1;
    byId('page-next').disabled = deviceState.page >= pages;
  }
  function resetPage() { deviceState.page = 1; renderDevices(); }
  ['device-search', 'status-filter', 'type-filter'].forEach(function (id) {
    byId(id).addEventListener(id === 'device-search' ? 'input' : 'change', resetPage);
  });
  byId('filter-reset').addEventListener('click', function () {
    byId('device-search').value = '';
    byId('status-filter').value = 'all';
    byId('type-filter').value = 'all';
    resetPage();
  });
  document.querySelectorAll('[data-sort]').forEach(function (button) {
    button.addEventListener('click', function () {
      var key = button.dataset.sort;
      if (deviceState.sort === key) deviceState.direction = deviceState.direction === 'asc' ? 'desc' : 'asc';
      else { deviceState.sort = key; deviceState.direction = 'asc'; }
      resetPage();
    });
  });
  byId('page-prev').addEventListener('click', function () { deviceState.page -= 1; renderDevices(); });
  byId('page-next').addEventListener('click', function () { deviceState.page += 1; renderDevices(); });

  function openDevice(id) {
    var device = devices.find(function (item) { return item.id === id; });
    if (!device) return;
    stopFlow();
    deviceState.selected = device;
    setText('drawer-title', device.id + ' · ' + device.name);
    setText('drawer-subtitle', device.type + ' / ' + device.group + ' / ' + statusMap[device.status].label);
    var facts = [
      ['固件版本', device.version], ['桌面应用', device.app], ['协议', device.protocol],
      ['硬件型号', device.hardware], ['协调器状态', device.coordinator], ['注册时间', device.enrolled],
      ['最近活动', formatRelative(device.activityAt)], ['真实电量采样', device.battery === null ? '未知' : absoluteTime(device.activityAt - 180000)], ['数据范围', '仅演示元数据']
    ];
    byId('drawer-facts').innerHTML = facts.map(function (fact) { return '<div class="detail-cell"><span>' + escapeHtml(fact[0]) + '</span><strong>' + escapeHtml(fact[1]) + '</strong></div>'; }).join('');
    var timeline = [
      { at: device.activityAt, title: device.activity, body: device.activityType + ' · App ' + device.app },
      { at: device.activityAt - 22 * 60000, title: '状态快照已接收', body: 'Kafka 已持久化，当前状态与缓存更新完成' },
      { at: device.activityAt - 56 * 60000, title: '设备连接状态确认', body: '桌面协调器提供可信状态，未上传音频与识别文本' }
    ];
    byId('drawer-timeline').innerHTML = timeline.map(function (event) { return '<li><time>' + absoluteTime(event.at) + '</time><strong>' + escapeHtml(event.title) + '</strong><p>' + escapeHtml(event.body) + '</p></li>'; }).join('');
    byId('drawer-backdrop').hidden = false;
    byId('device-drawer').hidden = false;
    document.body.style.overflow = 'hidden';
    byId('drawer-close').focus();
    if (window.VoiceStickCharts) window.VoiceStickCharts.updateDevice(device, deviceState.range);
  }
  function closeDevice() {
    byId('drawer-backdrop').hidden = true;
    byId('device-drawer').hidden = true;
    document.body.style.overflow = '';
  }
  byId('device-rows').addEventListener('click', function (event) {
    var row = event.target.closest('[data-device]');
    if (row) openDevice(row.dataset.device);
  });
  byId('device-rows').addEventListener('keydown', function (event) {
    var row = event.target.closest('[data-device]');
    if (row && (event.key === 'Enter' || event.key === ' ')) { event.preventDefault(); openDevice(row.dataset.device); }
  });
  byId('drawer-close').addEventListener('click', closeDevice);
  byId('drawer-backdrop').addEventListener('click', closeDevice);
  document.addEventListener('keydown', function (event) { if (event.key === 'Escape' && !byId('device-drawer').hidden) closeDevice(); });
  byId('trend-tabs').addEventListener('click', function (event) {
    var button = event.target.closest('[data-range]');
    if (!button || !deviceState.selected) return;
    deviceState.range = button.dataset.range;
    document.querySelectorAll('#trend-tabs .tab').forEach(function (tab) { tab.classList.toggle('active', tab === button); });
    if (window.VoiceStickCharts) window.VoiceStickCharts.updateDevice(deviceState.selected, deviceState.range);
  });
  renderDevices();

  var schemas = [
    {
      id: 'base', name: 'device_base', title: '设备基础信息表', purpose: 'PostgreSQL · 一台设备一份稳定档案，回答“它是谁、属于谁、是否仍在服役”。', note: '设备未经转移流程不能同时属于两个租户；退役后保留审计记录。',
      fields: [['tenant_id', 'UUID', '所属租户与隔离边界'], ['device_id', 'VARCHAR', 'VS-/RC- 设备唯一标识'], ['display_name', 'VARCHAR', '用户可编辑名称'], ['device_type', 'ENUM', 'StickS3 或 Xiaomi RC'], ['hardware_model', 'VARCHAR', '硬件型号'], ['device_group_id', 'UUID NULL', '所属设备组'], ['lifecycle_status', 'ENUM', 'active / disabled / retired'], ['enrolled_at', 'TIMESTAMP', '首次绑定时间'], ['enrollment_key_fingerprint', 'VARCHAR', '注册凭据指纹，不保存私钥'], ['metadata', 'JSONB', '非检索型扩展属性'], ['created_at / updated_at', 'TIMESTAMP', '档案审计时间']]
    },
    {
      id: 'current', name: 'device_current', title: '设备当前状态表', purpose: 'PostgreSQL · 一台设备仅一条记录，支撑列表、实时状态和最近活动。', note: '核心索引覆盖在线状态、设备组、语义版本和最近心跳；未知电量必须为 NULL。',
      fields: [['tenant_id / device_id', '联合主键', '关联设备档案'], ['cloud_online', 'BOOLEAN', '云端心跳是否有效'], ['local_link_state', 'ENUM', '桌面端与设备的连接状态'], ['battery_pct', 'SMALLINT NULL', '0–100，未知用 NULL'], ['charging', 'BOOLEAN NULL', '充电状态'], ['battery_source_at', 'TIMESTAMP NULL', '真实电量采样时间'], ['firmware_version', 'VARCHAR', '当前固件版本'], ['firmware_version_sort', 'BIGINT', '语义版本排序字段'], ['desktop_app_version', 'VARCHAR', '上报应用版本'], ['protocol_version', 'INTEGER', '设备协议版本'], ['reporter_installation_id', 'UUID', '当前上报安装实例'], ['last_heartbeat_at', 'TIMESTAMP', '最近云端心跳'], ['last_seen_at', 'TIMESTAMP', '最近有效设备状态'], ['last_activity_at', 'TIMESTAMP NULL', '最近活动时间'], ['last_activity_type', 'VARCHAR NULL', '最近活动类型'], ['last_activity_summary', 'VARCHAR NULL', '限制长度的脱敏概要'], ['snapshot_seq', 'BIGINT', '快照乱序与缺失检查'], ['source_timestamp', 'TIMESTAMP', '桌面端观察时间'], ['updated_at', 'TIMESTAMP', '云端更新时间']]
    },
    {
      id: 'activity', name: 'activity_log', title: '活动日志表', purpose: 'ClickHouse · 一台设备多条活动，支撑详情时间线、检索和审计。', note: '按月分区，排序键为 tenant_id、device_id、occurred_at、event_id；event_id 用于重发去重。',
      fields: [['tenant_id', 'UUID', '租户隔离键'], ['event_id', 'UUID', '全局去重键'], ['device_id', 'String', '关联设备'], ['occurred_at', 'DateTime64', '桌面端事件时间'], ['received_at', 'DateTime64', '云端接收时间'], ['activity_type', 'LowCardinality', '白名单活动类型'], ['summary', 'String', '模板生成的脱敏概要'], ['severity', 'LowCardinality', 'info / warning / error'], ['firmware_version', 'String', '事件发生时固件版本'], ['desktop_app_version', 'String', '上报应用版本'], ['reporter_installation_id', 'UUID', '实际上报来源'], ['attributes', 'JSON', '脱敏扩展属性'], ['schema_version', 'UInt16', '协议演进版本']]
    },
    {
      id: 'history', name: 'device_status_history', title: '状态历史表', purpose: 'ClickHouse · 保存变化点和无变化时的周期基准点，支撑电量与在线趋势。', note: '状态变化立即写入；无变化每 5 分钟保留一个点。无数据区间必须留空，不能自动连线伪装在线。',
      fields: [['tenant_id / device_id', '联合键', '租户与设备边界'], ['sampled_at', 'DateTime64', '历史采样时间'], ['cloud_online', 'BOOLEAN', '云端在线状态'], ['local_link_state', 'LowCardinality', 'BLE 连接状态'], ['battery_pct', 'Nullable(UInt8)', '历史电量'], ['charging', 'Nullable(Boolean)', '历史充电状态'], ['firmware_version', 'String', '版本变化标记'], ['battery_source_at', 'DateTime64', '真实电量源时间'], ['source_timestamp', 'DateTime64', '桌面端观察时间']]
    }
  ];
  function selectSchema(id) {
    var schema = schemas.find(function (item) { return item.id === id; }) || schemas[0];
    document.querySelectorAll('#schema-tabs .tab').forEach(function (button) {
      var active = button.dataset.schema === schema.id;
      button.classList.toggle('active', active);
      button.setAttribute('aria-selected', String(active));
    });
    setText('schema-title', schema.title + ' · ' + schema.name);
    setText('schema-purpose', schema.purpose);
    setText('schema-note', schema.note);
    byId('schema-fields').innerHTML = schema.fields.map(function (field) { return '<tr><td class="mono">' + escapeHtml(field[0]) + '</td><td>' + escapeHtml(field[1]) + '</td><td>' + escapeHtml(field[2]) + '</td></tr>'; }).join('');
  }
  byId('schema-tabs').innerHTML = schemas.map(function (schema, index) { return '<button class="tab' + (index === 0 ? ' active' : '') + '" type="button" role="tab" data-schema="' + schema.id + '" aria-selected="' + (index === 0) + '">' + schema.name + '</button>'; }).join('');
  byId('schema-tabs').addEventListener('click', function (event) { var button = event.target.closest('[data-schema]'); if (button) selectSchema(button.dataset.schema); });
  selectSchema('base');

  var milestones = [
    { code: 'M0', short: '协议与边界', title: '协议与边界冻结', deliverables: '遥测事件目录、隐私白名单、在线语义、RBAC 矩阵、容量模型和接口契约。', exit: '双端确认可提供全部字段；明确无音频和识别文本；评审通过数据模型。' },
    { code: 'M1', short: '最小链路', title: '最小可用链路', deliverables: '桌面端 Cloud Connector、设备注册、WSS 接入、Kafka、设备档案与当前状态、基础登录。', exit: '双端真实设备可注册并上报；断线重连不重复注册；ACK 与重试验证通过。' },
    { code: 'M2', short: '管理功能', title: '管理功能完整可用', deliverables: '设备列表、详情、筛选排序、活动日志、状态趋势、SSE 和角色权限。', exit: '功能验收通过；跨租户和越权测试通过；所有边界状态展示正确。' },
    { code: 'M3', short: '规模高可用', title: '规模化与高可用', deliverables: '十万设备压测环境、自动扩缩容、多可用区部署、缓存降级、备份恢复和告警。', exit: '12 万连接及三倍突发通过；P99 延迟达标；单节点和单可用区故障不造成整体不可用。' },
    { code: 'M4', short: '生产上线', title: '灰度与生产上线', deliverables: '灰度发布、数据看板、运维手册、回滚方案、安全审计、保留与删除策略。', exit: '灰度指标稳定；恢复演练通过；监控无盲区；完成生产验收后分批开放。' }
  ];
  function selectMilestone(index) {
    var item = milestones[index];
    document.querySelectorAll('.milestone').forEach(function (button, buttonIndex) { button.classList.toggle('active', buttonIndex === index); });
    setText('milestone-code', item.code);
    setText('milestone-title', item.title);
    setText('milestone-deliverables', item.deliverables);
    setText('milestone-exit', item.exit);
  }
  byId('roadmap-nav').innerHTML = milestones.map(function (item, index) { return '<button class="milestone' + (index === 0 ? ' active' : '') + '" type="button" data-milestone="' + index + '"><span>' + item.code + '</span><strong>' + item.short + '</strong><small>' + (index < 4 ? '完成后进入下一阶段' : '分批开放') + '</small></button>'; }).join('');
  byId('roadmap-nav').addEventListener('click', function (event) { var button = event.target.closest('[data-milestone]'); if (button) selectMilestone(Number(button.dataset.milestone)); });
  selectMilestone(0);

  var acceptanceItems = [
    '双端真实 StickS3 与小米遥控器均完成注册、心跳、活动和断线恢复验收。',
    '12 万长连接、4 万条/秒突发和集中重连压测通过。',
    '列表响应、端到端延迟和权限隔离达到指标。',
    '已 ACK 数据在消费者重启、消息重放和服务故障场景下不丢失、不重复。',
    '抓包与日志审计确认不包含音频、识别文本或注入内容。',
    '备份恢复、单节点故障、单可用区故障和云端不可用降级演练全部通过。'
  ];
  byId('acceptance-list').innerHTML = acceptanceItems.map(function (item, index) { return '<label class="acceptance-item"><input type="checkbox" data-acceptance="' + index + '"><span>' + escapeHtml(item) + '</span></label>'; }).join('');
  byId('acceptance-list').addEventListener('change', function () {
    var checked = document.querySelectorAll('[data-acceptance]:checked').length;
    setText('acceptance-count', checked + ' / ' + acceptanceItems.length);
    byId('acceptance-bar').style.width = (checked / acceptanceItems.length * 100) + '%';
  });

  function updateReadingProgress() {
    var max = document.documentElement.scrollHeight - window.innerHeight;
    var progress = max > 0 ? window.scrollY / max * 100 : 0;
    byId('reading-progress').style.width = Math.min(100, Math.max(0, progress)) + '%';
  }
  window.addEventListener('scroll', updateReadingProgress, { passive: true });
  window.addEventListener('resize', updateReadingProgress);
  updateReadingProgress();

  if ('IntersectionObserver' in window) {
    var links = Array.prototype.slice.call(document.querySelectorAll('.nav a'));
    var observer = new IntersectionObserver(function (entries) {
      entries.forEach(function (entry) {
        if (!entry.isIntersecting) return;
        links.forEach(function (link) { link.classList.toggle('active', link.getAttribute('href') === '#' + entry.target.id); });
      });
    }, { rootMargin: '-20% 0px -70% 0px' });
    document.querySelectorAll('main > .section').forEach(function (section) { observer.observe(section); });
  }
})();
