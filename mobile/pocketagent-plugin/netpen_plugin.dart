import 'dart:async';
import 'dart:convert';
import 'dart:io';

/// NetPen 手机版插件：通过本机回环接口 127.0.0.1:8799 查询 / 控制 NetPen 手机版
/// （本机分流：开关、域名规则、接管应用；远程管理：已配对电脑上的 NetPen 服务）。
/// NetPen 手机版只在 127.0.0.1 上监听，并且只允许本智能体调用，不经过任何外网或内网穿透。
const String netpenPluginBase = 'http://127.0.0.1:8799';

const List<Map<String, dynamic>> netpenTools = [
  {
    'type': 'function',
    'function': {
      'name': 'netpen_status',
      'description':
          '查询 NetPen 手机版本机分流的状态：分流是否运行、上游代理、已配对电脑、接管的应用及各自策略、域名规则、流量统计、最近错误。操作 NetPen 前先调用它了解现状。',
      'parameters': {
        'type': 'object',
        'properties': <String, dynamic>{},
        'required': <String>[],
      },
    },
  },
  {
    'type': 'function',
    'function': {
      'name': 'netpen_vpn',
      'description':
          '打开或关闭 NetPen 手机版的本机分流（只有被接管的应用的流量才会按规则走电脑代理；需先在 NetPen 里设置好接管应用）。如果返回要求先打开 App，就先用 phone_open_app 打开「NetPen 手机版」再重试。',
      'parameters': {
        'type': 'object',
        'properties': {
          'on': {'type': 'boolean', 'description': 'true 打开本机分流，false 关闭本机分流'},
        },
        'required': ['on'],
      },
    },
  },
  {
    'type': 'function',
    'function': {
      'name': 'netpen_rules',
      'description':
          '修改 NetPen 本机分流的域名规则。传 domain + policy 只新增或修改这一条规则（例如 domain="*.openai.com", policy="proxy"）；传 rules 则整段替换全部规则文本（每行格式：域名模式 proxy|direct|block，# 开头为注释）。规则变化后若分流在运行会自动重启生效。',
      'parameters': {
        'type': 'object',
        'properties': {
          'domain': {
            'type': 'string',
            'description': '域名模式：*.example.com（含子域）、example.com 或 *（全部）',
          },
          'policy': {
            'type': 'string',
            'enum': ['proxy', 'direct', 'block'],
            'description': 'proxy 走代理 / direct 直连 / block 禁止联网',
          },
          'rules': {'type': 'string', 'description': '整段规则文本（会替换现有全部规则）'},
        },
        'required': <String>[],
      },
    },
  },
  {
    'type': 'function',
    'function': {
      'name': 'netpen_app',
      'description':
          '把某个应用加入或更新 NetPen 本机分流的接管名单：proxy 该应用走代理、direct 该应用直连、block 禁止该应用联网、remove 移出接管名单（不再接管）。package 必须是应用包名，例如微信是 com.tencent.mm。',
      'parameters': {
        'type': 'object',
        'properties': {
          'package': {'type': 'string', 'description': '应用包名，例如 com.tencent.mm'},
          'policy': {
            'type': 'string',
            'enum': ['proxy', 'direct', 'block', 'remove'],
            'description': 'proxy 走代理 / direct 直连 / block 禁止联网 / remove 移出接管名单',
          },
        },
        'required': ['package', 'policy'],
      },
    },
  },
  {
    'type': 'function',
    'function': {
      'name': 'netpen_remote_status',
      'description':
          '查询已配对电脑上的 NetPen 状态：服务是否运行、控制通道是否连接、电脑当前上游 SOCKS5、可切换的加速器列表、电脑端流量统计。需要先配对过电脑。',
      'parameters': {
        'type': 'object',
        'properties': <String, dynamic>{},
        'required': <String>[],
      },
    },
  },
  {
    'type': 'function',
    'function': {
      'name': 'netpen_remote_service',
      'description':
          '控制电脑上的 NetPen 服务：start 启动服务，stop 停止服务，netfix 修复网络（临时停止并重新获取 DHCP），uninstall 停止并卸载服务。stop / netfix / uninstall 会中断电脑上的网络转发，必须先征得用户同意，再把 confirm 设为 true。',
      'parameters': {
        'type': 'object',
        'properties': {
          'action': {
            'type': 'string',
            'enum': ['start', 'stop', 'netfix', 'uninstall'],
            'description': '要执行的操作',
          },
          'confirm': {
            'type': 'boolean',
            'description': '用户已明确同意执行 stop / netfix / uninstall 时传 true',
          },
        },
        'required': ['action'],
      },
    },
  },
  {
    'type': 'function',
    'function': {
      'name': 'netpen_remote_upstream',
      'description':
          '切换电脑上 NetPen 转发使用的上游 SOCKS5：可以传 key（加速器名称或 key，先用 netpen_remote_status 查看电脑上的加速器列表），或直接传 socks（如 127.0.0.1:7897）。',
      'parameters': {
        'type': 'object',
        'properties': {
          'key': {'type': 'string', 'description': '加速器 key 或名称，例如 ziyoumao'},
          'socks': {'type': 'string', 'description': '直接指定上游 SOCKS5 地址 host:port'},
        },
        'required': <String>[],
      },
    },
  },
  {
    'type': 'function',
    'function': {
      'name': 'netpen_remote_rules',
      'description':
          '读取或替换电脑上 NetPen 的域名分流规则文件：不传 content 为读取当前规则；传 content 为整份保存并让电脑端重新加载生效（保存前建议先读取一次再在其基础上修改）。',
      'parameters': {
        'type': 'object',
        'properties': {
          'content': {'type': 'string', 'description': '整份规则文件内容；不传则只读取'},
        },
        'required': <String>[],
      },
    },
  },
  {
    'type': 'function',
    'function': {
      'name': 'netpen_remote_log',
      'description': '查看电脑上 NetPen 最近的运行日志，用于排查电脑端转发/规则/服务问题。',
      'parameters': {
        'type': 'object',
        'properties': {
          'tail': {'type': 'number', 'description': '读取最后多少行，默认 100，最大 500'},
        },
        'required': <String>[],
      },
    },
  },
];

/// 执行 netpen_* 插件工具，返回 JSON 文本（与其它内置工具一致）。
Future<String> netpenRunTool(String name, Map<String, dynamic> args) async {
  Map<String, dynamic> r;
  switch (name) {
    case 'netpen_status':
      r = await _netpenCall('GET', '/status');
      break;
    case 'netpen_vpn':
      final on = args['on'];
      final bool flag = on == true || on == 'true' || on == 1 || on == '1';
      r = await _netpenCall('POST', '/vpn', {'on': flag});
      break;
    case 'netpen_rules':
      final body = <String, dynamic>{};
      if (args['rules'] is String && (args['rules'] as String).isNotEmpty) {
        body['rules'] = args['rules'];
      } else if (args['domain'] is String && (args['domain'] as String).isNotEmpty) {
        body['domain'] = args['domain'];
        body['policy'] = (args['policy'] ?? 'proxy').toString();
      } else {
        return jsonEncode({
          'ok': false,
          'error': '请提供 domain + policy（改一条）或 rules（整段替换）',
        });
      }
      r = await _netpenCall('POST', '/rules', body);
      break;
    case 'netpen_app':
      final pkg = (args['package'] ?? '').toString().trim();
      if (pkg.isEmpty) {
        return jsonEncode({'ok': false, 'error': '缺少 package（应用包名）'});
      }
      r = await _netpenCall('POST', '/app', {
        'package': pkg,
        'policy': (args['policy'] ?? 'proxy').toString(),
      });
      break;
    case 'netpen_remote_status':
      r = await _netpenCall('GET', '/remote/status');
      break;
    case 'netpen_remote_service':
      final action = (args['action'] ?? '').toString().trim();
      if (action.isEmpty) {
        return jsonEncode({'ok': false, 'error': '缺少 action'});
      }
      r = await _netpenCall('POST', '/remote/service', {
        'action': action,
        'confirm': args['confirm'] == true || args['confirm'] == 'true',
      });
      break;
    case 'netpen_remote_upstream':
      final body = <String, dynamic>{};
      if (args['socks'] is String && (args['socks'] as String).trim().isNotEmpty) {
        body['socks'] = (args['socks'] as String).trim();
      }
      if (args['key'] is String && (args['key'] as String).trim().isNotEmpty) {
        body['key'] = (args['key'] as String).trim();
      }
      if (body.isEmpty) {
        return jsonEncode({'ok': false, 'error': '请提供 key（加速器名称）或 socks（host:port）'});
      }
      r = await _netpenCall('POST', '/remote/upstream', body);
      break;
    case 'netpen_remote_rules':
      if (args['content'] is String) {
        r = await _netpenCall('POST', '/remote/rules', {'content': args['content']});
      } else {
        r = await _netpenCall('GET', '/remote/rules');
      }
      break;
    case 'netpen_remote_log':
      var tail = 100;
      final t = args['tail'];
      if (t is num) tail = t.toInt();
      if (t is String) tail = int.tryParse(t) ?? 100;
      tail = tail.clamp(1, 500);
      r = await _netpenCall('GET', '/remote/log?tail=$tail');
      break;
    default:
      return jsonEncode({'ok': false, 'error': '未知的 NetPen 插件工具：$name'});
  }
  return _slimJson(r);
}

String _slimJson(Map<String, dynamic> r) {
  var text = jsonEncode(r);
  if (text.length > 12000) {
    // 防止超长内容撑爆模型上下文：保留前 12000 字符并注明已截断
    text = '${text.substring(0, 12000)}…（内容较长已截断）';
  }
  return text;
}

Future<Map<String, dynamic>> _netpenCall(
  String method,
  String path, [
  Map<String, dynamic>? body,
]) async {
  final client = HttpClient();
  client.connectionTimeout = const Duration(seconds: 4);
  try {
    final req = await client
        .openUrl(method, Uri.parse('$netpenPluginBase$path'))
        .timeout(const Duration(seconds: 6));
    req.headers.set('Content-Type', 'application/json; charset=utf-8');
    if (body != null) {
      final bytes = utf8.encode(jsonEncode(body));
      req.contentLength = bytes.length;
      req.add(bytes);
    }
    final resp =
        await req.close().timeout(const Duration(seconds: 100));
    final text = await resp
        .transform(utf8.decoder)
        .join()
        .timeout(const Duration(seconds: 100));
    try {
      final decoded = jsonDecode(text);
      if (decoded is Map) {
        final out = Map<String, dynamic>.from(decoded);
        if (resp.statusCode == 403) {
          out['ok'] = false;
        }
        return out;
      }
    } catch (_) {}
    return {
      'ok': false,
      'error': 'NetPen 插件返回内容无法解析：'
          '${text.length > 200 ? text.substring(0, 200) : text}',
    };
  } on SocketException catch (e) {
    return {
      'ok': false,
      'needs_open_app': true,
      'error': '连不上 NetPen 手机版的插件接口（127.0.0.1:8799，${e.message}）。'
          '请先用 phone_open_app 打开「NetPen 手机版」，等 1~2 秒后再重试。',
    };
  } on TimeoutException {
    return {
      'ok': false,
      'error': 'NetPen 插件接口响应超时，请稍后重试（如果是保存电脑规则，可先用 netpen_remote_status 确认电脑是否在线）',
    };
  } catch (e) {
    return {'ok': false, 'error': '调用 NetPen 插件失败：$e'};
  } finally {
    try {
      client.close(force: true);
    } catch (_) {}
  }
}