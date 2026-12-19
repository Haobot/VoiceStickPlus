(function () {
  'use strict';

  var style = getComputedStyle(document.documentElement);
  var accent = style.getPropertyValue('--accent').trim();
  var accent2 = style.getPropertyValue('--accent2').trim();
  var accent3 = style.getPropertyValue('--accent3').trim();
  var ink = style.getPropertyValue('--ink').trim();
  var muted = style.getPropertyValue('--muted').trim();
  var rule = style.getPropertyValue('--rule').trim();
  var bg = style.getPropertyValue('--bg').trim();
  var bg2 = style.getPropertyValue('--bg2').trim();
  var font = style.getPropertyValue('--font').trim();
  var deviceChart = null;
  var pendingDevice = null;
  var pendingRange = '24h';

  function tooltip() {
    return {
      trigger: 'axis',
      appendToBody: true,
      backgroundColor: bg2,
      borderColor: rule,
      textStyle: { color: ink, fontFamily: font }
    };
  }
  function axisStyle() {
    return {
      axisLine: { lineStyle: { color: rule } },
      axisLabel: { color: muted, fontFamily: font },
      splitLine: { lineStyle: { color: rule } },
      nameTextStyle: { color: muted, fontFamily: font }
    };
  }
  function listenResize(chart) {
    window.addEventListener('resize', function () { chart.resize(); });
  }

  var throughput = echarts.init(document.getElementById('chart-throughput'), null, { renderer: 'svg' });
  throughput.setOption({
    animation: false,
    color: [accent],
    tooltip: Object.assign(tooltip(), {
      formatter: function (items) {
        var item = items[0];
        return item.name + '<br/><strong>' + Number(item.value).toLocaleString('zh-CN') + ' 条/秒</strong>';
      }
    }),
    grid: { left: 118, right: 44, top: 26, bottom: 48 },
    xAxis: Object.assign(axisStyle(), { type: 'value', name: '消息 / 秒', max: 44000 }),
    yAxis: Object.assign(axisStyle(), { type: 'category', inverse: true, data: ['周期心跳', '活动事件估算', '三倍突发设计目标'], splitLine: { show: false } }),
    series: [{
      name: '吞吐', type: 'bar', barWidth: 30,
      data: [10000, 3334, 40000],
      itemStyle: {
        color: function (params) { return [accent, accent2, accent3][params.dataIndex]; },
        borderRadius: [0, 7, 7, 0]
      },
      label: { show: true, position: 'right', color: ink, fontFamily: font, formatter: function (params) { return Number(params.value).toLocaleString('zh-CN'); } }
    }]
  });
  listenResize(throughput);

  var latency = echarts.init(document.getElementById('chart-latency'), null, { renderer: 'svg' });
  var latencyParts = [
    { name: '等待心跳', value: 10, color: accent },
    { name: '接入与消费', value: 8, color: accent2 },
    { name: '查询或推送', value: 3, color: accent3 },
    { name: '浏览器呈现', value: 1, color: muted },
    { name: '安全余量', value: 8, color: rule }
  ];
  latency.setOption({
    animation: false,
    color: latencyParts.map(function (part) { return part.color; }),
    tooltip: Object.assign(tooltip(), {
      formatter: function (items) {
        var total = items.reduce(function (sum, item) { return sum + item.value; }, 0);
        return items.map(function (item) { return item.marker + item.seriesName + '：' + item.value + ' 秒'; }).join('<br/>') + '<br/><strong>总计：' + total + ' 秒</strong>';
      }
    }),
    legend: { bottom: 0, textStyle: { color: muted, fontFamily: font }, itemWidth: 14, itemHeight: 9 },
    grid: { left: 68, right: 30, top: 40, bottom: 90 },
    xAxis: Object.assign(axisStyle(), { type: 'value', max: 30, name: '秒' }),
    yAxis: Object.assign(axisStyle(), { type: 'category', data: ['端到端预算'], splitLine: { show: false } }),
    series: latencyParts.map(function (part) {
      return {
        name: part.name, type: 'bar', stack: 'latency', barWidth: 46, data: [part.value],
        itemStyle: { color: part.color },
        label: { show: true, position: 'inside', color: part.name === '安全余量' ? ink : bg2, fontFamily: font, formatter: '{c}s' }
      };
    })
  });
  listenResize(latency);

  function seedFromId(id) {
    return id.split('').reduce(function (sum, char) { return sum + char.charCodeAt(0); }, 0);
  }
  function buildDeviceSeries(device, range) {
    var points = range === '24h' ? 24 : 28;
    var step = range === '24h' ? 3600000 : 21600000;
    var seed = seedFromId(device.id);
    var base = device.battery === null ? 58 : device.battery;
    var labels = [];
    var battery = [];
    var online = [];
    var end = Date.now();
    for (var i = points - 1; i >= 0; i -= 1) {
      var index = points - 1 - i;
      var time = end - i * step;
      var wave = ((index * 7 + seed) % 9) - 4;
      var value = Math.max(5, Math.min(100, Math.round(base - index * (device.charging ? -0.45 : 0.3) + wave)));
      var offlineWindow = device.status === 'unreachable' ? index >= points - 4 : (device.status === 'disconnected' || device.status === 'disabled' ? index === points - 1 : false);
      labels.push(new Date(time).toLocaleString('zh-CN', { month: '2-digit', day: '2-digit', hour: '2-digit', minute: '2-digit', hour12: false }));
      battery.push(offlineWindow ? null : value);
      online.push(offlineWindow ? 0 : 1);
    }
    return { labels: labels, battery: battery, online: online };
  }
  function drawDeviceChart() {
    var element = document.getElementById('chart-device-battery');
    if (!pendingDevice || !element || element.clientWidth === 0) return;
    if (!deviceChart) {
      deviceChart = echarts.init(element, null, { renderer: 'svg' });
      listenResize(deviceChart);
    }
    var data = buildDeviceSeries(pendingDevice, pendingRange);
    deviceChart.setOption({
      animation: false,
      color: [accent, accent2],
      tooltip: Object.assign(tooltip(), {
        formatter: function (items) {
          var lines = items.map(function (item) {
            var value = item.seriesName === '在线状态' ? (item.value === 1 ? '在线' : '离线') : (item.value === null || item.value === undefined ? '无采样' : item.value + '%');
            return item.marker + item.seriesName + '：' + value;
          });
          return items[0].axisValue + '<br/>' + lines.join('<br/>');
        }
      }),
      legend: { top: 0, textStyle: { color: muted, fontFamily: font } },
      grid: { left: 48, right: 52, top: 44, bottom: 48 },
      xAxis: Object.assign(axisStyle(), { type: 'category', data: data.labels, boundaryGap: false, splitLine: { show: false }, axisLabel: { color: muted, fontFamily: font, interval: Math.floor(data.labels.length / 6) } }),
      yAxis: [
        Object.assign(axisStyle(), { type: 'value', min: 0, max: 100, name: '电量 %' }),
        Object.assign(axisStyle(), { type: 'value', min: 0, max: 1, interval: 1, name: '在线', splitLine: { show: false }, axisLabel: { color: muted, fontFamily: font, formatter: function (value) { return value === 1 ? '在线' : '离线'; } } })
      ],
      series: [
        { name: '剩余电量', type: 'line', data: data.battery, connectNulls: false, showSymbol: false, lineStyle: { color: accent, width: 3 }, itemStyle: { color: accent }, areaStyle: { color: accent, opacity: 0.1 } },
        { name: '在线状态', type: 'line', yAxisIndex: 1, step: 'end', data: data.online, showSymbol: false, lineStyle: { color: accent2, width: 2, type: 'dashed' }, itemStyle: { color: accent2 } }
      ]
    }, true);
    deviceChart.resize();
  }

  window.VoiceStickCharts = {
    updateDevice: function (device, range) {
      pendingDevice = device;
      pendingRange = range || '24h';
      window.requestAnimationFrame(drawDeviceChart);
    }
  };
})();
