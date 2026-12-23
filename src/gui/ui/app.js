(() => {
  'use strict';

  const post = (msg) => {
    if (window.chrome && window.chrome.webview) {
      window.chrome.webview.postMessage(msg);
    }
  };

  // Perceptually spaced 16-hue nick palettes calibrated for dark and light canvases.
  const NICK_COLORS_DARK = [
    '#7ef5c0', '#6cc6ff', '#f6b868', '#d29bff',
    '#ff889c', '#5cd9d5', '#ff9d76', '#b4e878',
    '#94abff', '#f592d6', '#f2dc74', '#79d89c',
    '#6ce3f7', '#ff9b6a', '#c7a6ff', '#f28b82',
  ];
  const NICK_COLORS_LIGHT = [
    '#0a7a50', '#0d63b8', '#a85c06', '#7c3aed',
    '#c81e45', '#0c7475', '#c2410c', '#4d7c0f',
    '#3b4fc4', '#b81d78', '#946800', '#157347',
    '#0b6e8c', '#b84214', '#6d28d9', '#b91c1c',
  ];

  // Semantic micro-glyphs for non-chat IRC status & presence events.
  const EVENT_META = {
    join:   { glyph: '\u2192', cls: 'ev-join',   label: 'Join' },
    part:   { glyph: '\u2190', cls: 'ev-part',   label: 'Part' },
    quit:   { glyph: '\u00d7', cls: 'ev-quit',   label: 'Quit' },
    kick:   { glyph: '\u2298', cls: 'ev-kick',   label: 'Kick' },
    nick:   { glyph: '\u21c4', cls: 'ev-nick',   label: 'Nick' },
    mode:   { glyph: '\u00b1', cls: 'ev-mode',   label: 'Mode' },
    topic:  { glyph: '\u25c8', cls: 'ev-topic',  label: 'Topic' },
    error:  { glyph: '!',      cls: 'ev-error',  label: 'Error' },
    system: { glyph: '\u00b7', cls: 'ev-system', label: 'System' },
  };

  // mIRC 0..15 palettes calibrated for dark and light canvas readability.
  const MIRC_COLORS_DARK = [
    '#f3f6f8', '#606c80', '#5a8dee', '#5ad48a',
    '#ff6b81', '#d97b66', '#c58af9', '#f2a65a',
    '#f7dc6f', '#8efac4', '#4cd4c0', '#67e8f9',
    '#7aa2f7', '#f28cd0', '#9aa6b8', '#cfd7e3',
  ];
  const MIRC_COLORS_LIGHT = [
    '#64748b', '#111827', '#1d4ed8', '#15803d',
    '#dc2626', '#9a3412', '#7e22ce', '#c2410c',
    '#a16207', '#0d8a5c', '#0f766e', '#0284c7',
    '#2563eb', '#be185d', '#475569', '#6b7280',
  ];

  const VALID_THEMES = new Set(['carbon', 'slate', 'obsidian', 'mist', 'paper']);
  const normalizeTheme = (t) => (VALID_THEMES.has(t) ? t : 'carbon');
  const isLightTheme = (t) => t === 'mist' || t === 'paper';

  const SLASH_COMMANDS = [
    { cmd: '/join', hint: '#channel [key]' },
    { cmd: '/part', hint: '[#channel] [reason]' },
    { cmd: '/msg', hint: '<target> <message>' },
    { cmd: '/query', hint: '<nick> [message]' },
    { cmd: '/me', hint: '<action>' },
    { cmd: '/notice', hint: '<target> <message>' },
    { cmd: '/nick', hint: '<new_nick>' },
    { cmd: '/topic', hint: '[new topic]' },
    { cmd: '/whois', hint: '<nick>' },
    { cmd: '/who', hint: '[#channel|mask]' },
    { cmd: '/invite', hint: '<nick> [#channel]' },
    { cmd: '/kick', hint: '<nick> [reason]' },
    { cmd: '/ban', hint: '<nick|mask>' },
    { cmd: '/unban', hint: '<mask>' },
    { cmd: '/op', hint: '<nick>' },
    { cmd: '/deop', hint: '<nick>' },
    { cmd: '/voice', hint: '<nick>' },
    { cmd: '/devoice', hint: '<nick>' },
    { cmd: '/mode', hint: '[target] <modes>' },
    { cmd: '/away', hint: '[reason]' },
    { cmd: '/back', hint: 'clear away status' },
    { cmd: '/motd', hint: '[server]' },
    { cmd: '/lusers', hint: 'server user stats' },
    { cmd: '/time', hint: '[server]' },
    { cmd: '/version', hint: '[nick]' },
    { cmd: '/cycle', hint: '[#channel]' },
    { cmd: '/ns', hint: '<NickServ command>' },
    { cmd: '/cs', hint: '<ChanServ command>' },
    { cmd: '/znc', hint: '<ZNC command>' },
    { cmd: '/chathistory', hint: '[count]' },
    { cmd: '/ignore', hint: '<nick>' },
    { cmd: '/unignore', hint: '<nick>' },
    { cmd: '/ctcp', hint: '<nick> <CMD>' },
    { cmd: '/raw', hint: '<IRC wire line>' },
    { cmd: '/clear', hint: 'clear active buffer' },
    { cmd: '/close', hint: 'close active buffer' },
    { cmd: '/reconnect', hint: 'reconnect server' },
    { cmd: '/disconnect', hint: 'disconnect server' },
    { cmd: '/quit', hint: '[message]' },
    { cmd: '/help', hint: 'show command list' },
  ];

  const $ = (id) => document.getElementById(id);
  const el = (tag, cls, text) => {
    const n = document.createElement(tag);
    if (cls) n.className = cls;
    if (text !== undefined) n.textContent = text;
    return n;
  };

  const state = {
    version: '0.7.0',
    webviewVersion: '',
    installMode: 'portable',
    startWithWindows: false,
    defaultLogsDir: '',
    activeLogsDir: '',
    license: '',
    fontLicense: '',
    systemFonts: [],
    config: { networks: [], ui: {} },
    presets: [],
    hasSecrets: {},
    networks: new Map(), // id -> snapshot
    networkOrder: [],
    activeNet: '',
    activeTarget: '*status',
    messages: new Map(),   // "net\0target" -> entry[]
    bufferMeta: new Map(), // "net\0target" -> { hasMoreHistory, oldestArchiveDate, chathistorySupported, cap }
    members: new Map(),    // "net\0target" -> member[]
    history: new Map(),    // "net\0target" -> { items: [], idx: 0 }
    drafts: new Map(),     // "net\0target" -> string
    pendingHistoryAnchor: null,
    pendingJump: null,
    jumpFlashTimer: null,
    programmaticJumpUntil: 0,
    stickToBottom: true,
    sidebarVisible: true,
    membersVisible: true,
    update: null,
    updateDismissed: false,
    searchReqId: 0,
    searchHits: [],
    searchIdx: -1,
    activeTheme: 'carbon',
    pendingTheme: 'carbon',
    pendingLayout: 'columns',
    previewLayout: '',
    nickColChars: 4,
    complete: { open: false, items: [], idx: 0, start: 0, end: 0 },
    palette: { items: [], idx: 0 },
  };

  const bufKey = (net, target) => `${net}\0${target.toLowerCase()}`;

  const formatTime = (ms) => {
    const d = new Date(ms);
    const pad = (v) => String(v).padStart(2, '0');
    const sec = state.config.ui && state.config.ui.timestampSeconds;
    return sec
      ? `${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`
      : `${pad(d.getHours())}:${pad(d.getMinutes())}`;
  };

  const localDateKey = (ms) => {
    const d = new Date(ms);
    const pad = (v) => String(v).padStart(2, '0');
    return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}`;
  };

  const formatDateDivider = (ms) => {
    const key = localDateKey(ms);
    const now = Date.now();
    if (key === localDateKey(now)) return 'Today';
    if (key === localDateKey(now - 86400000)) return 'Yesterday';
    return new Date(ms).toLocaleDateString(undefined, {
      weekday: 'short',
      year: 'numeric',
      month: 'short',
      day: 'numeric',
    });
  };

  const fmtBytes = (b) => {
    if (!b || b < 1024) return `${b || 0} B`;
    if (b < 1048576) return `${(b / 1024).toFixed(1)} KB`;
    return `${(b / 1048576).toFixed(1)} MB`;
  };

  const showToast = (text, level = 'info') => {
    const t = el('div', `toast ${level === 'error' ? 'error' : ''}`, text);
    $('toastStack').appendChild(t);
    setTimeout(() => t.remove(), 4200);
  };

  const cssFontStack = (family) => {
    const clean = (family || 'Geist Mono').replace(/["\\;\r\n]/g, '').trim() || 'Geist Mono';
    return `"${clean}", "Geist Mono", "Cascadia Mono", Consolas, "Segoe UI Symbol", "Segoe UI Emoji", monospace`;
  };

  const getNickColor = (idx) => {
    const pal = isLightTheme(state.activeTheme) ? NICK_COLORS_LIGHT : NICK_COLORS_DARK;
    return pal[((idx || 0) % pal.length + pal.length) % pal.length];
  };

  const getMircColor = (idx) => {
    const pal = isLightTheme(state.activeTheme) ? MIRC_COLORS_LIGHT : MIRC_COLORS_DARK;
    return typeof idx === 'number' && idx >= 0 && idx < pal.length ? pal[idx] : '';
  };

  const applyThemeAttr = (theme) => {
    const t = normalizeTheme(theme);
    const polarityChanged = isLightTheme(t) !== isLightTheme(state.activeTheme);
    state.activeTheme = t;
    document.documentElement.dataset.theme = t;
    return polarityChanged;
  };

  const activeLayout = () =>
    state.previewLayout || ((state.config.ui && state.config.ui.messageLayout) === 'cozy' ? 'cozy' : 'columns');

  const stripIrcFormatting = (s) =>
    (s || '')
      .replace(/\x03(?:\d{1,2}(?:,\d{1,2})?)?/g, '')
      .replace(/\x04[0-9a-fA-F]{6}(?:,[0-9a-fA-F]{6})?/g, '')
      .replace(/[\x02\x0f\x11\x16\x1d\x1e\x1f]/g, '');

  const entryNickChars = (entry) => {
    if (!entry || !entry.sender) return 0;
    if (entry.kind !== 'message' && entry.kind !== 'notice') return 0;
    return (entry.prefix ? 1 : 0) + entry.sender.length + (entry.kind === 'notice' ? 2 : 0);
  };

  const applyNickColWidth = (chars) => {
    const clamped = Math.max(4, Math.min(15, chars));
    state.nickColChars = clamped;
    const sz = (state.config.ui && state.config.ui.fontSize) || 13;
    const px = Math.round(clamped * sz * 0.62 + 14);
    $('messageFeed').style.setProperty('--nick-col-w', `${px}px`);
  };

  const applyFeedClasses = () => {
    const ui = state.config.ui || {};
    const feed = $('messageFeed');
    const layout = activeLayout();
    feed.classList.toggle('layout-columns', layout === 'columns');
    feed.classList.toggle('layout-cozy', layout === 'cozy');
    feed.classList.toggle('status-feed', state.activeTarget === '*status');
    feed.classList.toggle('no-ts', ui.showTimestamps === false);
    feed.classList.toggle('with-sec', !!ui.timestampSeconds);
  };

  // --- Layout & Config Application ---
  const applyUiConfig = () => {
    const ui = state.config.ui || {};
    applyThemeAttr(ui.theme || 'carbon');
    document.documentElement.style.setProperty('--font-mono', cssFontStack(ui.fontFamily));
    document.documentElement.style.setProperty('--msg-size', `${ui.fontSize || 13}px`);
    document.documentElement.style.setProperty('--sidebar-w', `${ui.sidebarWidth || 248}px`);
    document.documentElement.style.setProperty('--members-w', `${ui.membersWidth || 224}px`);
    document.body.classList.toggle('mono-ui', !!ui.monoUi);

    applyFeedClasses();
    state.membersVisible = ui.showMembersPanel !== false;
    updateShellGrid();
  };

  const updateShellGrid = () => {
    const app = $('app');
    const net = state.networks.get(state.activeNet);
    const buf = net && (net.buffers || []).find((b) => b.name.toLowerCase() === state.activeTarget.toLowerCase());
    const showMembers = state.membersVisible && buf && buf.isChannel;
    app.classList.toggle('no-sidebar', !state.sidebarVisible);
    app.classList.toggle('no-members', !showMembers);
    $('btnToggleSidebar').classList.toggle('active', state.sidebarVisible);
    $('btnToggleMembers').classList.toggle('active', showMembers);
  };

  // --- Sidebar Network Tree ---
  const renderSidebar = () => {
    const tree = $('networkTree');
    tree.innerHTML = '';

    for (const netId of state.networkOrder) {
      const net = state.networks.get(netId);
      if (!net) continue;

      const buffers = net.buffers || [{ name: '*status', isChannel: false }];
      const statusBuf = buffers.find((b) => b.name === '*status') || { unread: 0, mentions: 0 };
      const statusActive = state.activeNet === netId && state.activeTarget.toLowerCase() === '*status';

      const group = el('div', 'net-group');
      const head = el(
        'div',
        `net-header${statusActive ? ' active' : ''}${statusBuf.unread > 0 ? ' unread' : ''}`
      );
      head.appendChild(el('span', `status-dot ${net.error ? 'error' : net.state}`));
      head.appendChild(el('span', 'net-name', net.name || net.host));
      if (statusBuf.mentions > 0) {
        head.appendChild(el('span', 'badge-mention', String(statusBuf.mentions)));
      } else if (statusBuf.unread > 0) {
        head.appendChild(el('span', 'badge-unread'));
      }
      const editBtn = el('button', 'net-edit', '\u270e');
      editBtn.title = 'Edit network';
      editBtn.onclick = (e) => {
        e.stopPropagation();
        openNetworkModal(netId);
      };
      head.appendChild(editBtn);
      head.onclick = () => selectBuffer(netId, '*status');
      head.oncontextmenu = (e) => {
        e.preventDefault();
        openContextMenu(e.clientX, e.clientY, [
          net.state === 'connected' || net.state === 'connecting' || net.state === 'registering'
            ? { label: 'Disconnect', action: () => post({ type: 'disconnect', net: netId }) }
            : { label: 'Connect', action: () => post({ type: 'connect', net: netId }) },
          { label: 'Join channel...', action: () => promptJoin(netId) },
          { label: 'Clear status', action: () => post({ type: 'clearBuffer', net: netId, target: '*status' }) },
          { sep: true },
          { label: 'Edit network...', action: () => openNetworkModal(netId) },
        ]);
      };
      group.appendChild(head);

      const channelBufs = buffers.filter((b) => b.name !== '*status');
      if (channelBufs.length) {
        const children = el('div', 'net-children');
        for (const b of channelBufs) {
          const isActive = state.activeNet === netId && state.activeTarget.toLowerCase() === b.name.toLowerCase();
          const row = el(
            'div',
            `buf-item${isActive ? ' active' : ''}${b.unread > 0 ? ' unread' : ''}${b.isChannel && !b.joined ? ' parted' : ''}`
          );
          const sigil = b.isChannel ? '#' : '@';
          row.appendChild(el('span', 'buf-sigil', sigil));
          row.appendChild(el('span', 'buf-name', b.isChannel ? b.name.replace(/^[#&]/, '') : b.name));

          if (b.mentions > 0) {
            row.appendChild(el('span', 'badge-mention', String(b.mentions)));
          } else if (b.unread > 0) {
            row.appendChild(el('span', 'badge-unread'));
          }

          row.onclick = () => selectBuffer(netId, b.name);
          row.oncontextmenu = (e) => {
            e.preventDefault();
            const items = [
              { label: 'Load 300 older', action: () => { selectBuffer(netId, b.name); requestLoadHistory(false); } },
              { label: 'Load entire backlog', action: () => { selectBuffer(netId, b.name); requestLoadHistory(true); } },
              { sep: true },
              { label: 'Clear messages', action: () => post({ type: 'clearBuffer', net: netId, target: b.name }) },
            ];
            if (b.isChannel && !b.joined) {
              items.unshift({ label: `Rejoin ${b.name}`, action: () => post({ type: 'send', net: netId, target: '*status', text: `/join ${b.name}` }) });
            }
            items.push({ label: b.isChannel ? 'Part & close' : 'Close query', danger: true, action: () => post({ type: 'closeBuffer', net: netId, target: b.name }) });
            openContextMenu(e.clientX, e.clientY, items);
          };
          children.appendChild(row);
        }
        group.appendChild(children);
      }

      tree.appendChild(group);
    }
  };

  // --- Header & Empty State ---
  const renderHeader = () => {
    const net = state.networks.get(state.activeNet);
    if (!net) {
      $('headerSigil').textContent = '\u2318';
      $('headerTitle').textContent = 'Nullex';
      $('headerModes').classList.add('hidden');
      $('headerTopic').textContent = '';
      $('connDot').className = 'status-dot';
      $('connLabel').textContent = 'Offline';
      $('composerNick').textContent = 'nullex';
      $('composerInput').placeholder = 'Message or /command...';
      $('composerTls').textContent = '';
      $('emptyHero').classList.remove('hidden');
      $('btnHeroConnect').classList.add('hidden');
      updateShellGrid();
      return;
    }

    const buf = (net.buffers || []).find((b) => b.name.toLowerCase() === state.activeTarget.toLowerCase());
    const isStatus = state.activeTarget === '*status';
    $('headerSigil').textContent = isStatus ? '\u2318' : buf && buf.isChannel ? '#' : '@';
    $('headerTitle').textContent = isStatus ? `${net.name} \u00b7 Status` : state.activeTarget.replace(/^[#&]/, '');

    if (buf && buf.modes) {
      $('headerModes').textContent = `+${buf.modes}`;
      $('headerModes').classList.remove('hidden');
    } else {
      $('headerModes').classList.add('hidden');
    }
    const cleanTopic = stripIrcFormatting(buf && buf.topic);
    $('headerTopic').textContent = cleanTopic;
    $('headerTopic').title = cleanTopic;

    $('connDot').className = `status-dot ${net.error ? 'error' : net.state}`;
    const lat = typeof net.latencyMs === 'number' && net.latencyMs >= 0 ? ` \u00b7 ${net.latencyMs}ms` : '';
    const stateLabel = net.state === 'connected' ? `Connected${lat}` : net.state;
    $('connLabel').textContent = stateLabel;
    $('composerNick').textContent = net.nick || 'nullex';
    $('composerInput').placeholder = isStatus
      ? `Run /command on ${net.name}...`
      : `Message ${state.activeTarget} or /command...`;

    if (net.tlsProtocol) {
      $('composerTls').textContent = `${net.tlsProtocol} ${net.tlsCipher || ''} ${net.tlsVerified ? '\u2713' : '(unverified)'}`;
    } else if (net.state === 'connected') {
      $('composerTls').textContent = 'Plaintext';
    } else {
      $('composerTls').textContent = `${net.host}:${net.port}`;
    }

    const msgs = state.messages.get(bufKey(state.activeNet, state.activeTarget)) || [];
    const showHero = isStatus && net.state === 'disconnected' && msgs.length === 0;
    $('emptyHero').classList.toggle('hidden', !showHero);
    $('btnHeroConnect').classList.remove('hidden');
    $('btnHeroConnect').textContent = `Connect to ${net.name}`;
    updateShellGrid();
  };

  // --- Rich Text & Message Feed Rendering ---
  const appendLinkedText = (parent, text) => {
    const re = /(https?:\/\/[^\s<>()]+|ircs?:\/\/[^\s<>()]+|(?:^|\s)(#[a-zA-Z0-9_.\-+]+))/g;
    let last = 0;
    let m;
    while ((m = re.exec(text)) !== null) {
      const full = m[0];
      const idx = m.index;
      if (m[2]) {
        const leadingSpace = full.length - m[2].length;
        if (idx + leadingSpace > last) parent.appendChild(document.createTextNode(text.slice(last, idx + leadingSpace)));
        const chan = m[2];
        const a = el('span', 'msg-chan-link', chan);
        a.onclick = () => post({ type: 'send', net: state.activeNet, target: '*status', text: `/join ${chan}` });
        parent.appendChild(a);
        last = idx + full.length;
      } else {
        if (idx > last) parent.appendChild(document.createTextNode(text.slice(last, idx)));
        let url = full.replace(/[.,!?;:]+$/, '');
        const trailing = full.slice(url.length);
        const a = el('a', 'msg-link', url);
        a.href = '#';
        a.onclick = (e) => {
          e.preventDefault();
          post({ type: 'openExternal', url });
        };
        parent.appendChild(a);
        if (trailing) parent.appendChild(document.createTextNode(trailing));
        last = idx + full.length;
      }
    }
    if (last < text.length) parent.appendChild(document.createTextNode(text.slice(last)));
  };

  const renderSpans = (container, entry) => {
    const spans = entry.spans && entry.spans.length ? entry.spans : [{ t: entry.text || '' }];
    for (const sp of spans) {
      const cls = [];
      if (sp.b) cls.push('irc-b');
      if (sp.i) cls.push('irc-i');
      if (sp.u) cls.push('irc-u');
      if (sp.s) cls.push('irc-s');
      if (sp.m) cls.push('irc-m');
      const node = el('span', cls.join(' '));
      if (sp.fgh) node.style.color = sp.fgh;
      else if (getMircColor(sp.fg)) node.style.color = getMircColor(sp.fg);
      if (sp.bgh) node.style.background = sp.bgh;
      else if (getMircColor(sp.bg)) node.style.background = getMircColor(sp.bg);
      appendLinkedText(node, sp.t || '');
      container.appendChild(node);
    }
  };

  const shouldHideEvent = (e) => {
    const ui = state.config.ui || {};
    if (ui.showJoinPart === false && (e.kind === 'join' || e.kind === 'part' || e.kind === 'quit')) {
      return true;
    }
    return false;
  };

  const prefixClass = (pfx) => {
    if (!pfx) return '';
    if ('~&@'.includes(pfx)) return 'pfx-op';
    if (pfx === '%') return 'pfx-halfop';
    return 'pfx-voice';
  };

  const renderEventText = (container, entry) => {
    const t = entry.text || '';
    if (entry.kind === 'topic' || entry.kind === 'system' || entry.kind === 'error') {
      renderSpans(container, entry);
      return;
    }
    const appendParts = (parts) => {
      for (const [cls, val, link] of parts) {
        if (!val) continue;
        const s = el('span', cls);
        if (link) appendLinkedText(s, val);
        else s.textContent = val;
        container.appendChild(s);
      }
    };
    let m;
    if (entry.kind === 'join' && (m = t.match(/^(\S+)\s+(joined)\s+(.*)$/))) {
      appendParts([['ev-nick', m[1]], ['ev-verb', ` ${m[2]} `], ['ev-verb', m[3], true]]);
      return;
    }
    if (entry.kind === 'part' && (m = t.match(/^(\S+)\s+(left)\s+(\S+)(?:\s+(\(.*\)))?$/))) {
      appendParts([['ev-nick', m[1]], ['ev-verb', ` ${m[2]} ${m[3]}`], m[4] ? ['ev-reason', ` ${m[4]}`] : []]);
      return;
    }
    if (entry.kind === 'quit' && (m = t.match(/^(\S+)\s+(quit)(?:\s+(\(.*\)))?$/))) {
      appendParts([['ev-nick', m[1]], ['ev-verb', ` ${m[2]}`], m[3] ? ['ev-reason', ` ${m[3]}`] : []]);
      return;
    }
    if (entry.kind === 'nick' && (m = t.match(/^(\S+)\s+is now known as\s+(\S+)$/))) {
      appendParts([['ev-nick', m[1]], ['ev-verb', ' is now known as '], ['ev-nick', m[2]]]);
      return;
    }
    if (entry.kind === 'kick' && (m = t.match(/^(\S+)\s+(kicked)\s+(\S+)(?:\s+(\(.*\)))?$/))) {
      appendParts([['ev-nick', m[1]], ['ev-verb', ` ${m[2]} `], ['ev-nick', m[3]], m[4] ? ['ev-reason', ` ${m[4]}`] : []]);
      return;
    }
    if (entry.kind === 'mode' && entry.sender && t.startsWith(`${entry.sender} `)) {
      appendParts([['ev-nick', entry.sender], ['ev-verb', t.slice(entry.sender.length)]]);
      return;
    }
    renderSpans(container, entry);
  };

  const buildMessageRow = (entry, prev) => {
    const meta = EVENT_META[entry.kind] || null;
    const isEvent = !!meta;
    const isStatusBuf = state.activeTarget === '*status';
    const columns = !isStatusBuf && activeLayout() === 'columns';
    const prevIsEvent = !!(prev && EVENT_META[prev.kind]);
    const grouped =
      !isEvent &&
      !isStatusBuf &&
      prev &&
      !prevIsEvent &&
      Boolean(prev.backlog) === Boolean(entry.backlog) &&
      localDateKey(prev.ts) === localDateKey(entry.ts) &&
      prev.kind === 'message' &&
      entry.kind === 'message' &&
      prev.sender === entry.sender &&
      Math.abs(entry.ts - prev.ts) < 300000;

    const rowCls = [
      'msg-row',
      grouped ? 'grouped' : '',
      entry.backlog ? 'backlog-row' : '',
      entry.highlight ? 'highlight' : '',
      entry.self ? 'self' : '',
      isEvent ? `event-row ${meta.cls}` : 'chat-row',
      entry.kind === 'error' ? 'error-row' : '',
      entry.kind === 'action' ? 'action-row' : '',
      entry.kind === 'notice' ? 'notice-row' : '',
      !isEvent && prevIsEvent ? 'after-event' : '',
      isEvent && prev && !prevIsEvent ? 'event-start' : '',
    ].filter(Boolean).join(' ');

    const row = el('div', rowCls);
    row._entry = entry;
    if (entry.id) row.dataset.entryId = String(entry.id);
    row.appendChild(el('span', 'msg-ts', formatTime(entry.ts)));

    const nickColor = getNickColor(entry.color);

    if (isStatusBuf) {
      const gutter = el('div', 'msg-status-gutter');
      gutter.appendChild(el('span', `ev-glyph ${meta ? meta.cls : 'ev-system'}`, meta ? meta.glyph : '\u00b7'));
      row.appendChild(gutter);

      const bodyWrap = el('div', 'msg-body-wrap');
      const textEl = el('div', `msg-text${entry.kind === 'notice' ? ' msg-notice' : ''}`);
      if (!isEvent && entry.sender) {
        const s = el('span', 'msg-nick', `${entry.sender}: `);
        s.style.color = nickColor;
        textEl.appendChild(s);
      }
      renderSpans(textEl, entry);
      bodyWrap.appendChild(textEl);
      row.appendChild(bodyWrap);
    } else if (columns) {
      const head = el('div', 'msg-head');
      if (isEvent) {
        const g = el('span', `ev-glyph ${meta.cls}`, meta.glyph);
        g.title = meta.label;
        head.appendChild(g);
      } else if (!grouped) {
        if (entry.kind === 'action') {
          const star = el('span', 'msg-action-star', '*');
          star.style.color = nickColor;
          head.appendChild(star);
        } else if (entry.sender) {
          if (entry.kind === 'notice') head.appendChild(el('span', 'msg-notice-tag', 'N'));
          if (entry.prefix) head.appendChild(el('span', `msg-prefix ${prefixClass(entry.prefix)}`, entry.prefix));
          const nick = el('span', 'msg-nick', entry.sender);
          nick.title = entry.sender;
          nick.style.color = nickColor;
          nick.onclick = () => insertMention(entry.sender);
          head.appendChild(nick);
        } else if (entry.kind === 'notice') {
          head.appendChild(el('span', 'msg-notice-tag', 'NOTICE'));
        }
      }
      row.appendChild(head);

      const bodyWrap = el('div', 'msg-body-wrap');
      const textEl = el(
        'div',
        `msg-text${entry.kind === 'action' ? ' msg-action' : ''}${entry.kind === 'notice' ? ' msg-notice' : ''}`
      );
      if (entry.kind === 'action' && entry.sender) {
        const who = el('span', 'msg-nick', `${entry.sender} `);
        who.style.color = nickColor;
        who.onclick = () => insertMention(entry.sender);
        textEl.appendChild(who);
        renderSpans(textEl, entry);
      } else if (isEvent) {
        renderEventText(textEl, entry);
      } else {
        renderSpans(textEl, entry);
      }
      bodyWrap.appendChild(textEl);
      row.appendChild(bodyWrap);
    } else {
      const bodyWrap = el('div', 'msg-body-wrap');
      if (!grouped && !isEvent && entry.sender && entry.kind !== 'action') {
        const head = el('div', 'msg-head');
        if (entry.prefix) head.appendChild(el('span', `msg-prefix ${prefixClass(entry.prefix)}`, entry.prefix));
        const nick = el('span', 'msg-nick', entry.sender);
        nick.style.color = nickColor;
        nick.onclick = () => insertMention(entry.sender);
        head.appendChild(nick);
        if (entry.kind === 'notice') head.appendChild(el('span', 'msg-notice-tag', 'NOTICE'));
        bodyWrap.appendChild(head);
      }

      const textEl = el(
        'div',
        `msg-text${entry.kind === 'action' ? ' msg-action' : ''}${entry.kind === 'notice' ? ' msg-notice' : ''}${isEvent ? ' event-inline' : ''}`
      );
      if (isEvent) {
        const g = el('span', `ev-glyph ${meta.cls}`, meta.glyph);
        g.title = meta.label;
        textEl.appendChild(g);
        const evBody = el('span', 'ev-body');
        renderEventText(evBody, entry);
        textEl.appendChild(evBody);
      } else {
        if (entry.kind === 'action' && entry.sender) {
          const star = el('span', 'msg-nick', `* ${entry.sender} `);
          star.style.color = nickColor;
          textEl.appendChild(star);
        }
        renderSpans(textEl, entry);
      }
      bodyWrap.appendChild(textEl);
      row.appendChild(bodyWrap);
    }

    row.oncontextmenu = (e) => {
      e.preventDefault();
      const items = [
        { label: 'Copy message', action: () => navigator.clipboard && navigator.clipboard.writeText(entry.text || '') },
      ];
      if (entry.sender) {
        items.push({ label: `Mention ${entry.sender}`, action: () => insertMention(entry.sender) });
        items.push({ label: `Open DM with ${entry.sender}`, action: () => post({ type: 'openQuery', net: state.activeNet, nick: entry.sender }) });
        items.push({ label: `Whois ${entry.sender}`, action: () => post({ type: 'send', net: state.activeNet, target: state.activeTarget, text: `/whois ${entry.sender}` }) });
      }
      openContextMenu(e.clientX, e.clientY, items);
    };
    return row;
  };

  const buildLiveDivider = () => {
    const d = el('div', 'live-divider');
    d.appendChild(el('span', 'live-divider-label', 'LIVE'));
    return d;
  };

  const buildDateDivider = (ms) => {
    const d = el('div', 'date-divider');
    d.appendChild(el('span', 'date-divider-label', formatDateDivider(ms)));
    return d;
  };

  const requestLoadHistory = (loadAll, triggerBtn) => {
    if (!state.activeNet || state.activeTarget === '*status') return;
    const feed = $('messageFeed');
    state.pendingHistoryAnchor = {
      key: bufKey(state.activeNet, state.activeTarget),
      prevScrollHeight: feed.scrollHeight,
      prevScrollTop: feed.scrollTop,
    };
    if (triggerBtn) triggerBtn.disabled = true;
    post({
      type: 'loadHistory',
      net: state.activeNet,
      target: state.activeTarget,
      all: !!loadAll,
    });
  };

  const buildHistoryBar = (netId, target) => {
    if (!netId || !target || target === '*status') return null;
    const key = bufKey(netId, target);
    const meta = state.bufferMeta.get(key) || {};
    const net = state.networks.get(netId);
    const chSupported = Boolean(
      meta.chathistorySupported || (net && Array.isArray(net.caps) && net.caps.includes('draft/chathistory'))
    );
    const hasMore = Boolean(meta.hasMoreHistory);
    if (!hasMore && !chSupported) return null;

    const bar = el('div', 'history-bar');
    const infoText = hasMore
      ? meta.oldestArchiveDate
        ? `Archived logs since ${meta.oldestArchiveDate}`
        : 'Older archived logs available'
      : 'Older server history available';
    bar.appendChild(el('span', 'history-bar-meta', infoText));

    const actions = el('div', 'history-bar-actions');
    const btnOlder = el('button', 'history-btn', 'Load 300 older');
    btnOlder.type = 'button';
    btnOlder.onclick = () => requestLoadHistory(false, btnOlder);
    actions.appendChild(btnOlder);

    if (hasMore) {
      const btnAll = el('button', 'history-btn primary', 'Load entire backlog');
      btnAll.type = 'button';
      btnAll.onclick = () => requestLoadHistory(true, btnAll);
      actions.appendChild(btnAll);
    }
    bar.appendChild(actions);
    return bar;
  };

  const syncHistoryBarInPlace = () => {
    const feed = $('messageFeed');
    const existing = feed.querySelector(':scope > .history-bar');
    const oldH = existing ? existing.offsetHeight + 12 : 0;
    if (existing) existing.remove();

    const nextBar = buildHistoryBar(state.activeNet, state.activeTarget);
    let newH = 0;
    if (nextBar) {
      feed.insertBefore(nextBar, feed.firstChild);
      newH = nextBar.offsetHeight + 12;
    }
    if (!state.stickToBottom && newH !== oldH) {
      feed.scrollTop = Math.max(0, feed.scrollTop + (newH - oldH));
    }
  };

  const normalizeSearchText = (s) =>
    stripIrcFormatting(s || '').replace(/[\r\n\0]/g, ' ').trim();

  const formatSearchTime = (ms) => {
    if (!ms) return '';
    const today = localDateKey(Date.now());
    const dKey = localDateKey(ms);
    return dKey === today ? formatTime(ms) : `${dKey} ${formatTime(ms)}`;
  };

  const appendMarkedText = (container, text, query) => {
    const clean = normalizeSearchText(text);
    const q = (query || '').trim();
    if (!q) {
      container.textContent = clean;
      return;
    }
    const lower = clean.toLowerCase();
    const qLower = q.toLowerCase();
    let pos = 0;
    let idx;
    while ((idx = lower.indexOf(qLower, pos)) !== -1) {
      if (idx > pos) container.appendChild(document.createTextNode(clean.slice(pos, idx)));
      container.appendChild(el('mark', 'search-mark', clean.slice(idx, idx + q.length)));
      pos = idx + q.length;
    }
    if (pos < clean.length) container.appendChild(document.createTextNode(clean.slice(pos)));
  };

  const findMatchingRow = (feed, jump) => {
    if (!feed || !jump) return null;
    const rows = feed.getElementsByClassName('msg-row');
    if (jump.id > 0) {
      for (let i = 0; i < rows.length; i++) {
        const e = rows[i]._entry;
        if (e && e.id === jump.id) return rows[i];
      }
    }
    const wantSender = (jump.sender || '').toLowerCase();
    const wantText = normalizeSearchText(jump.text);
    const wantTs = jump.ts || 0;
    let bestExact = null;
    let bestExactDiff = Infinity;
    let bestLoose = null;
    let bestLooseDiff = Infinity;
    for (let i = 0; i < rows.length; i++) {
      const e = rows[i]._entry;
      if (!e) continue;
      const diff = Math.abs((e.ts || 0) - wantTs);
      if (diff > 3000) continue;
      const sender = (e.sender || '').toLowerCase();
      if (wantSender && sender !== wantSender) continue;
      const text = normalizeSearchText(e.text);
      if (diff <= 2000 && text === wantText) {
        if (diff < bestExactDiff) {
          bestExact = rows[i];
          bestExactDiff = diff;
        }
      } else if (wantText && (text.includes(wantText) || wantText.includes(text))) {
        if (diff < bestLooseDiff) {
          bestLoose = rows[i];
          bestLooseDiff = diff;
        }
      }
    }
    return bestExact || bestLoose;
  };

  const flashJumpedRow = (row) => {
    if (!row) return;
    clearTimeout(state.jumpFlashTimer);
    $('messageFeed').querySelectorAll('.msg-row.jump-flash').forEach((n) => n.classList.remove('jump-flash'));
    void row.offsetWidth;
    row.classList.add('jump-flash');
    state.jumpFlashTimer = setTimeout(() => row.classList.remove('jump-flash'), 2200);
  };

  const scrollRowIntoFeed = (feed, row, smooth) => {
    const feedRect = feed.getBoundingClientRect();
    const rowRect = row.getBoundingClientRect();
    const offsetInFeed = (rowRect.top - feedRect.top) + feed.scrollTop;
    const idealTop = offsetInFeed - Math.max(0, (feed.clientHeight - rowRect.height) / 2);
    const maxTop = Math.max(0, feed.scrollHeight - feed.clientHeight);
    const clampedTop = Math.max(0, Math.min(maxTop, Math.round(idealTop)));
    const willStick = maxTop - clampedTop < 32;
    state.stickToBottom = willStick;
    $('btnJumpLatest').classList.toggle('hidden', willStick);
    if (smooth) {
      if (!willStick) state.programmaticJumpUntil = performance.now() + 480;
      feed.scrollTo({ top: clampedTop, behavior: 'smooth' });
    } else {
      feed.scrollTop = clampedTop;
    }
    flashJumpedRow(row);
  };

  const setActiveSearchHit = (idx) => {
    state.searchIdx = idx;
    const rows = $('searchResults').querySelectorAll('.search-hit');
    rows.forEach((r, i) => {
      const on = i === idx;
      r.classList.toggle('active', on);
      if (on) r.scrollIntoView({ block: 'nearest' });
    });
  };

  const jumpToSearchResult = (hit, idx = -1) => {
    if (!hit || !hit.net || !hit.target) return;
    if (idx >= 0) setActiveSearchHit(idx);
    const feed = $('messageFeed');
    const sameBuf =
      hit.net === state.activeNet &&
      hit.target.toLowerCase() === state.activeTarget.toLowerCase();

    if (sameBuf) {
      const row = findMatchingRow(feed, hit);
      if (row) {
        state.pendingJump = null;
        scrollRowIntoFeed(feed, row, true);
        return;
      }
    }

    state.pendingJump = {
      net: hit.net,
      target: hit.target,
      id: hit.id || 0,
      ts: hit.ts || 0,
      sender: hit.sender || '',
      text: hit.text || '',
      kind: hit.kind || 'message',
      awaitingHost: true,
    };
    state.stickToBottom = false;

    if (!sameBuf) {
      saveActiveDraft();
      closeComplete();
      state.activeNet = hit.net;
      state.activeTarget = hit.target;
      restoreActiveDraft();
      renderSidebar();
      renderHeader();
      renderFeed();
      renderMembers();
    }
    post({ type: 'jumpToMessage', net: hit.net, target: hit.target, ts: hit.ts || 0, id: hit.id || 0 });
  };

  const renderFeed = () => {
    applyFeedClasses();
    const feed = $('messageFeed');
    const key = bufKey(state.activeNet, state.activeTarget);
    const list = state.messages.get(key) || [];
    const sameBuf = feed.dataset.bufKey === key;
    let anchor =
      state.pendingHistoryAnchor && state.pendingHistoryAnchor.key === key
        ? state.pendingHistoryAnchor
        : null;
    if (anchor) state.pendingHistoryAnchor = null;
    if (!anchor && sameBuf && !state.stickToBottom && feed.scrollHeight > 0) {
      anchor = { prevScrollHeight: feed.scrollHeight, prevScrollTop: feed.scrollTop };
    }
    feed.dataset.bufKey = key;

    let maxChars = 4;
    for (const entry of list) {
      if (shouldHideEvent(entry)) continue;
      const c = entryNickChars(entry);
      if (c > maxChars) maxChars = c;
    }
    applyNickColWidth(maxChars);
    const frag = document.createDocumentFragment();
    const isStatus = state.activeTarget === '*status';
    if (!isStatus) {
      const bar = buildHistoryBar(state.activeNet, state.activeTarget);
      if (bar) frag.appendChild(bar);
    }

    const todayKey = localDateKey(Date.now());
    let prev = null;
    for (const entry of list) {
      if (shouldHideEvent(entry)) continue;
      if (!isStatus) {
        const curDay = localDateKey(entry.ts);
        const prevDay = prev ? localDateKey(prev.ts) : null;
        if ((prevDay && curDay !== prevDay) || (!prevDay && curDay !== todayKey)) {
          frag.appendChild(buildDateDivider(entry.ts));
        }
        if (prev && prev.backlog && !entry.backlog) {
          frag.appendChild(buildLiveDivider());
        }
      }
      frag.appendChild(buildMessageRow(entry, prev));
      prev = entry;
    }
    feed.innerHTML = '';
    feed.appendChild(frag);
    const pendingMatch =
      state.pendingJump &&
      state.pendingJump.net === state.activeNet &&
      state.pendingJump.target.toLowerCase() === state.activeTarget.toLowerCase();
    if (pendingMatch) {
      const targetRow = findMatchingRow(feed, state.pendingJump);
      if (targetRow) {
        scrollRowIntoFeed(feed, targetRow, false);
        if (!state.pendingJump.awaitingHost) state.pendingJump = null;
      }
    } else if (anchor) {
      const delta = feed.scrollHeight - anchor.prevScrollHeight;
      feed.scrollTop = Math.max(0, anchor.prevScrollTop + delta);
      state.stickToBottom = feed.scrollHeight - feed.scrollTop - feed.clientHeight < 32;
      $('btnJumpLatest').classList.toggle('hidden', state.stickToBottom);
    } else if (state.stickToBottom) {
      feed.scrollTop = feed.scrollHeight;
      $('btnJumpLatest').classList.add('hidden');
    }
  };

  const appendEntryToFeed = (entry) => {
    const key = bufKey(entry.net, entry.target);
    let list = state.messages.get(key);
    if (!list) {
      list = [];
      state.messages.set(key, list);
    }
    const meta = state.bufferMeta.get(key);
    const cap = Math.max(4000, Math.min(50000, (meta && meta.cap) || 4000));
    let prev = null;
    for (let i = list.length - 1; i >= 0; i--) {
      if (!shouldHideEvent(list[i])) {
        prev = list[i];
        break;
      }
    }
    list.push(entry);
    if (list.length > cap) list.shift();

    if (entry.net !== state.activeNet || entry.target.toLowerCase() !== state.activeTarget.toLowerCase()) {
      return;
    }
    if (shouldHideEvent(entry)) return;
    const c = entryNickChars(entry);
    if (c > state.nickColChars) applyNickColWidth(c);
    $('emptyHero').classList.add('hidden');
    const feed = $('messageFeed');
    if (state.activeTarget !== '*status') {
      if (prev && localDateKey(prev.ts) !== localDateKey(entry.ts)) {
        feed.appendChild(buildDateDivider(entry.ts));
      }
      if (prev && prev.backlog && !entry.backlog) {
        feed.appendChild(buildLiveDivider());
      }
    }
    feed.appendChild(buildMessageRow(entry, prev));
    if (feed.children.length > cap + 64) {
      const firstRow = feed.querySelector(':scope > .msg-row, :scope > .date-divider, :scope > .live-divider');
      if (firstRow) firstRow.remove();
    }
    if (state.stickToBottom) {
      feed.scrollTop = feed.scrollHeight;
    } else {
      $('btnJumpLatest').classList.remove('hidden');
    }
  };

  // --- Members Panel ---
  const renderMembers = () => {
    const listEl = $('membersList');
    const members = state.members.get(bufKey(state.activeNet, state.activeTarget)) || [];
    const filter = ($('membersFilter').value || '').trim().toLowerCase();
    const filtered = filter ? members.filter((m) => m.nick.toLowerCase().includes(filter)) : members;
    $('membersCount').textContent = String(filtered.length);

    const groups = [
      { label: 'Operators', items: [] },
      { label: 'Voiced', items: [] },
      { label: 'Members', items: [] },
    ];
    for (const m of filtered) {
      if (m.prefix && '~&@%'.includes(m.prefix)) groups[0].items.push(m);
      else if (m.prefix === '+') groups[1].items.push(m);
      else groups[2].items.push(m);
    }

    const frag = document.createDocumentFragment();
    for (const g of groups) {
      if (!g.items.length) continue;
      frag.appendChild(el('div', 'member-group-label', `${g.label} \u2014 ${g.items.length}`));
      for (const m of g.items) {
        const row = el('div', `member-row${m.away ? ' away' : ''}`);
        row.appendChild(el('span', 'member-pfx', m.prefix || ''));
        const nick = el('span', 'member-nick', m.nick);
        nick.style.color = getNickColor(m.color);
        row.appendChild(nick);
        row.onclick = () => insertMention(m.nick);
        row.ondblclick = () => post({ type: 'openQuery', net: state.activeNet, nick: m.nick });
        row.oncontextmenu = (e) => {
          e.preventDefault();
          openContextMenu(e.clientX, e.clientY, [
            { label: `Direct message ${m.nick}`, action: () => post({ type: 'openQuery', net: state.activeNet, nick: m.nick }) },
            { label: `Whois ${m.nick}`, action: () => post({ type: 'send', net: state.activeNet, target: state.activeTarget, text: `/whois ${m.nick}` }) },
            { label: `Mention ${m.nick}`, action: () => insertMention(m.nick) },
            { sep: true },
            { label: 'Give Op (+o)', action: () => post({ type: 'send', net: state.activeNet, target: state.activeTarget, text: `/op ${m.nick}` }) },
            { label: 'Give Voice (+v)', action: () => post({ type: 'send', net: state.activeNet, target: state.activeTarget, text: `/voice ${m.nick}` }) },
            { label: `Kick ${m.nick}`, danger: true, action: () => post({ type: 'send', net: state.activeNet, target: state.activeTarget, text: `/kick ${m.nick}` }) },
            { label: `Ignore ${m.nick}`, danger: true, action: () => post({ type: 'send', net: state.activeNet, target: state.activeTarget, text: `/ignore ${m.nick}` }) },
          ]);
        };
        frag.appendChild(row);
      }
    }
    listEl.innerHTML = '';
    listEl.appendChild(frag);
  };

  // --- Buffer Selection & Per-Buffer Drafts ---
  const resizeComposer = () => {
    const input = $('composerInput');
    input.style.height = 'auto';
    input.style.height = `${Math.min(input.scrollHeight, 120)}px`;
  };

  const saveActiveDraft = () => {
    if (!state.activeNet) return;
    const key = bufKey(state.activeNet, state.activeTarget);
    const val = $('composerInput').value;
    if (val) state.drafts.set(key, val);
    else state.drafts.delete(key);
  };

  const restoreActiveDraft = () => {
    const input = $('composerInput');
    const key = state.activeNet ? bufKey(state.activeNet, state.activeTarget) : '';
    input.value = (key && state.drafts.get(key)) || '';
    resizeComposer();
    const len = input.value.length;
    input.setSelectionRange(len, len);
  };

  const selectBuffer = (netId, target) => {
    saveActiveDraft();
    closeComplete();
    state.pendingJump = null;
    state.activeNet = netId;
    state.activeTarget = target;
    state.stickToBottom = true;
    restoreActiveDraft();
    post({ type: 'selectBuffer', net: netId, target });
    renderSidebar();
    renderHeader();
    renderFeed();
    renderMembers();
    if (
      !$('searchDrawer').classList.contains('hidden') &&
      $('searchScope').value === 'buffer' &&
      $('searchInput').value.trim()
    ) {
      runSearch();
    }
    $('composerInput').focus();
  };

  const insertMention = (nick) => {
    const input = $('composerInput');
    const val = input.value;
    const needsLeadSpace = val.length > 0 && !/\s$/.test(val);
    const suffix = val.trim().length === 0 ? `${nick}: ` : `${needsLeadSpace ? ' ' : ''}${nick} `;
    input.value = val + suffix;
    saveActiveDraft();
    resizeComposer();
    input.focus();
  };

  const promptJoin = (netId) => {
    selectBuffer(netId, '*status');
    const input = $('composerInput');
    input.value = '/join #';
    saveActiveDraft();
    resizeComposer();
    input.focus();
  };

  // --- Tab Completion ---
  const closeComplete = () => {
    state.complete.open = false;
    $('completePopup').classList.add('hidden');
  };

  const triggerTabComplete = () => {
    const input = $('composerInput');
    const val = input.value;
    const caret = input.selectionStart;
    const before = val.slice(0, caret);
    const tokenStart = before.search(/[^\s]+$/);
    if (tokenStart < 0) return false;
    const token = before.slice(tokenStart);
    const lower = token.toLowerCase();

    let candidates = [];
    if (tokenStart === 0 && token.startsWith('/')) {
      candidates = SLASH_COMMANDS
        .filter((c) => c.cmd.startsWith(lower))
        .map((c) => ({ insert: c.cmd + ' ', label: c.cmd, hint: c.hint }));
    } else if (token.startsWith('#')) {
      const net = state.networks.get(state.activeNet);
      const bufs = (net && net.buffers) || [];
      candidates = bufs
        .filter((b) => b.isChannel && b.name.toLowerCase().startsWith(lower))
        .map((b) => ({ insert: b.name + ' ', label: b.name, hint: 'channel' }));
    } else {
      const members = state.members.get(bufKey(state.activeNet, state.activeTarget)) || [];
      candidates = members
        .filter((m) => m.nick.toLowerCase().startsWith(lower))
        .map((m) => ({
          insert: tokenStart === 0 ? `${m.nick}: ` : `${m.nick} `,
          label: `${m.prefix || ''}${m.nick}`,
          hint: m.away ? 'away' : 'member',
        }));
    }

    if (!candidates.length) {
      closeComplete();
      return false;
    }

    if (candidates.length === 1) {
      applyCompletion(candidates[0].insert, tokenStart, caret);
      closeComplete();
      return true;
    }

    state.complete = { open: true, items: candidates.slice(0, 12), idx: 0, start: tokenStart, end: caret };
    renderCompletePopup();
    return true;
  };

  const applyCompletion = (text, start, end) => {
    const input = $('composerInput');
    input.value = input.value.slice(0, start) + text + input.value.slice(end);
    const pos = start + text.length;
    input.setSelectionRange(pos, pos);
    saveActiveDraft();
    resizeComposer();
  };

  const renderCompletePopup = () => {
    const pop = $('completePopup');
    pop.innerHTML = '';
    state.complete.items.forEach((item, i) => {
      const row = el('div', `complete-item${i === state.complete.idx ? ' active' : ''}`);
      row.appendChild(el('span', 'mono', item.label));
      row.appendChild(el('span', 'muted small', item.hint));
      row.onmousedown = (e) => {
        e.preventDefault();
        applyCompletion(item.insert, state.complete.start, state.complete.end);
        closeComplete();
      };
      pop.appendChild(row);
    });
    pop.classList.remove('hidden');
  };

  // --- Composer Submission & History ---
  const sendComposer = () => {
    const input = $('composerInput');
    const raw = input.value;
    if (!raw.trim() || !state.activeNet) return;
    closeComplete();

    const key = bufKey(state.activeNet, state.activeTarget);
    let h = state.history.get(key);
    if (!h) {
      h = { items: [], idx: 0 };
      state.history.set(key, h);
    }
    if (!h.items.length || h.items[h.items.length - 1] !== raw) h.items.push(raw);
    if (h.items.length > 100) h.items.shift();
    h.idx = h.items.length;

    post({ type: 'send', net: state.activeNet, target: state.activeTarget, text: raw });
    state.drafts.delete(key);
    input.value = '';
    input.style.height = 'auto';
  };

  // --- Command Palette (Ctrl+K) ---
  const openPalette = () => {
    $('paletteBackdrop').classList.remove('hidden');
    $('paletteInput').value = '';
    renderPalette();
    $('paletteInput').focus();
  };

  const closePalette = () => $('paletteBackdrop').classList.add('hidden');

  const renderPalette = () => {
    const q = ($('paletteInput').value || '').trim().toLowerCase();
    const items = [];
    for (const netId of state.networkOrder) {
      const net = state.networks.get(netId);
      if (!net) continue;
      for (const b of net.buffers || []) {
        const label = b.name === '*status' ? net.name : `${b.name} (${net.name})`;
        if (!q || label.toLowerCase().includes(q)) {
          items.push({ label, hint: b.unread ? `${b.unread} unread` : b.name === '*status' ? `server \u00b7 ${net.state}` : net.state, run: () => selectBuffer(netId, b.name) });
        }
      }
    }
    const actions = [
      { label: 'Open Server List', hint: 'Ctrl+L', run: () => openServerListModal() },
      { label: 'Add IRC Network...', hint: 'Ctrl+N', run: () => openNetworkModal(null) },
      { label: 'Open Settings', hint: 'Ctrl+,', run: () => openSettingsModal('appearance') },
      { label: 'Search Logs', hint: 'Ctrl+F', run: () => openSearchDrawer() },
      ...(state.activeNet && state.activeTarget !== '*status'
        ? [{ label: 'Load Entire Backlog', hint: state.activeTarget, run: () => requestLoadHistory(true) }]
        : []),
      { label: 'Open Logs Folder', hint: 'Explorer', run: () => post({ type: 'openLogsFolder', path: '' }) },
      { label: 'Check for Updates', hint: 'GitHub Releases', run: () => post({ type: 'checkUpdate' }) },
      { label: 'Quit Nullex', hint: 'Ctrl+Q', run: () => post({ type: 'quitApp' }) },
    ];
    for (const a of actions) {
      if (!q || a.label.toLowerCase().includes(q)) items.push(a);
    }

    state.palette = { items: items.slice(0, 20), idx: 0 };
    const list = $('paletteList');
    list.innerHTML = '';
    state.palette.items.forEach((it, i) => {
      const row = el('div', `palette-item${i === 0 ? ' active' : ''}`);
      row.appendChild(el('span', '', it.label));
      row.appendChild(el('span', 'muted small mono', it.hint));
      row.onclick = () => {
        closePalette();
        it.run();
      };
      list.appendChild(row);
    });
  };

  // --- Search Drawer (Ctrl+F) ---
  const openSearchDrawer = () => {
    $('searchDrawer').classList.remove('hidden');
    $('searchInput').focus();
    $('searchInput').select();
  };

  const closeSearchDrawer = () => {
    $('searchDrawer').classList.add('hidden');
    $('composerInput').focus();
  };

  let searchTimer = null;
  const runSearch = () => {
    const q = $('searchInput').value.trim();
    if (!q) {
      $('searchResults').innerHTML = '';
      return;
    }
    const scope = $('searchScope').value;
    state.searchReqId += 1;
    post({
      type: 'searchLogs',
      reqId: state.searchReqId,
      query: q,
      net: scope === 'all' ? '' : state.activeNet,
      target: scope === 'buffer' ? state.activeTarget : '',
    });
  };

  // --- Server List Modal ---
  const renderServerList = () => {
    const body = $('serverListBody');
    const q = ($('serverListFilter').value || '').trim().toLowerCase();
    const nets = state.config.networks || [];
    const filtered = q
      ? nets.filter((n) => `${n.name} ${n.host} ${n.nick} ${(n.autoJoin || []).join(' ')}`.toLowerCase().includes(q))
      : nets;

    $('serverListCount').textContent = String(nets.length);
    body.innerHTML = '';

    if (!filtered.length) {
      body.appendChild(el('div', 'server-empty', nets.length ? 'No matching servers.' : 'No servers configured yet. Click "+ Add Server" to get started.'));
      return;
    }

    for (const cfgNet of filtered) {
      const live = state.networks.get(cfgNet.id) || { state: 'disconnected', nick: cfgNet.nick };
      const isActive = live.state === 'connected' || live.state === 'connecting' || live.state === 'registering';

      const card = el('div', 'server-card');
      const main = el('div', 'server-card-main');

      const top = el('div', 'server-card-top');
      top.appendChild(el('span', `status-dot ${live.error ? 'error' : live.state}`));
      top.appendChild(el('span', 'server-card-name', cfgNet.name || cfgNet.host));
      top.appendChild(el('span', 'server-card-addr mono', `${cfgNet.host}:${cfgNet.port}`));
      top.appendChild(el('span', `pill mono${cfgNet.tls ? ' pill-mint' : ''}`, cfgNet.tls ? 'TLS' : 'Plain'));
      if (cfgNet.sasl && cfgNet.sasl !== 'none') {
        top.appendChild(el('span', 'pill mono', `SASL ${cfgNet.sasl.toUpperCase()}`));
      }
      if (cfgNet.autoConnect) top.appendChild(el('span', 'pill', 'Auto'));
      if (live.state === 'connected' && typeof live.latencyMs === 'number' && live.latencyMs >= 0) {
        top.appendChild(el('span', 'pill mono', `${live.latencyMs}ms`));
      }
      main.appendChild(top);

      const joinStr = (cfgNet.autoJoin || []).length ? ` \u00b7 ${(cfgNet.autoJoin || []).join(', ')}` : '';
      const subText = `${live.nick || cfgNet.nick}${joinStr}${live.error ? ` \u00b7 ${live.error}` : ''}`;
      main.appendChild(el('div', 'server-card-sub mono', subText));
      card.appendChild(main);

      const actions = el('div', 'server-card-actions');
      const connBtn = el('button', `btn btn-sm ${isActive ? 'btn-ghost' : 'btn-mint'}`, isActive ? 'Disconnect' : 'Connect');
      connBtn.type = 'button';
      connBtn.onclick = () => {
        post({ type: isActive ? 'disconnect' : 'connect', net: cfgNet.id });
        if (!isActive) selectBuffer(cfgNet.id, '*status');
      };
      const editBtn = el('button', 'btn btn-sm btn-ghost', 'Edit');
      editBtn.type = 'button';
      editBtn.onclick = () => openNetworkModal(cfgNet.id);

      const delBtn = el('button', 'icon-btn', '\u00d7');
      delBtn.type = 'button';
      delBtn.title = `Remove ${cfgNet.name || cfgNet.host}`;
      delBtn.onclick = () => post({ type: 'removeNetwork', net: cfgNet.id });

      actions.appendChild(connBtn);
      actions.appendChild(editBtn);
      actions.appendChild(delBtn);
      card.appendChild(actions);
      body.appendChild(card);
    }
  };

  const openServerListModal = () => {
    $('serverListFilter').value = '';
    renderServerList();
    $('serverListModal').classList.remove('hidden');
    $('serverListFilter').focus();
  };

  // --- Network Modal ---
  const openNetworkModal = (netId) => {
    const existing = netId ? (state.config.networks || []).find((n) => n.id === netId) : null;
    $('netModalTitle').textContent = existing ? `Edit ${existing.name}` : 'Add IRC Network';
    $('btnDeleteNet').classList.toggle('hidden', !existing);

    const pRow = $('presetRow');
    pRow.innerHTML = '';
    if (!existing) {
      for (const p of state.presets || []) {
        const chip = el('button', 'preset-chip', p.name);
        chip.type = 'button';
        chip.onclick = () => {
          $('netName').value = p.name;
          $('netHost').value = p.host;
          $('netPort').value = String(p.port);
          $('netTls').checked = !!p.tls;
        };
        pRow.appendChild(chip);
      }
    }

    $('netId').value = existing ? existing.id : '';
    $('netName').value = existing ? existing.name : '';
    $('netHost').value = existing ? existing.host : '';
    $('netPort').value = String(existing ? existing.port : 6697);
    $('netTls').checked = existing ? !!existing.tls : true;
    $('netTlsVerify').checked = existing ? existing.tlsVerify !== false : true;
    $('netTlsPin').value = existing ? existing.tlsPinSha256 || '' : '';
    $('netNick').value = existing ? existing.nick : 'nullex_user';
    $('netAltNick').value = existing ? existing.altNick || '' : 'nullex_user_';
    $('netUser').value = existing ? existing.username || 'nullex' : 'nullex';
    $('netReal').value = existing ? existing.realname || 'Nullex IRC' : 'Nullex IRC';
    $('netSasl').value = existing ? existing.sasl || 'none' : 'none';
    $('netSaslUser').value = existing ? existing.saslUsername || '' : '';
    $('netSaslPass').value = '';
    $('netSaslPass').placeholder =
      existing && state.hasSecrets[`${existing.id}:sasl`] ? 'Stored in DPAPI (leave blank to keep)' : 'Encrypted via Windows DPAPI';
    $('netCertThumb').value = existing ? existing.clientCertThumbprint || '' : '';
    $('netAutoJoin').value = existing ? (existing.autoJoin || []).join(', ') : '';
    $('netServerPass').value = '';
    $('netServerPass').placeholder =
      existing && state.hasSecrets[`${existing.id}:server`] ? 'Stored in DPAPI (leave blank to keep)' : 'Optional PASS';
    $('netAutoConnect').checked = existing ? !!existing.autoConnect : false;
    $('netAutoReconnect').checked = existing ? existing.autoReconnect !== false : true;

    $('networkModal').classList.remove('hidden');
    $('netName').focus();
  };

  const saveNetworkModal = (connectNow) => {
    const host = $('netHost').value.trim();
    if (!host) {
      showToast('Server host is required', 'error');
      return;
    }
    const autoJoin = $('netAutoJoin').value
      .split(',')
      .map((s) => s.trim())
      .filter(Boolean);
    const payload = {
      type: 'saveNetwork',
      connectNow,
      network: {
        id: $('netId').value.trim(),
        name: $('netName').value.trim() || host,
        host,
        port: Number($('netPort').value) || 6697,
        tls: $('netTls').checked,
        tlsVerify: $('netTlsVerify').checked,
        tlsPinSha256: $('netTlsPin').value.trim(),
        clientCertThumbprint: $('netCertThumb').value.trim(),
        nick: $('netNick').value.trim() || 'nullex_user',
        altNick: $('netAltNick').value.trim(),
        username: $('netUser').value.trim() || 'nullex',
        realname: $('netReal').value.trim() || 'Nullex IRC',
        sasl: $('netSasl').value,
        saslUsername: $('netSaslUser').value.trim(),
        autoJoin,
        autoConnect: $('netAutoConnect').checked,
        autoReconnect: $('netAutoReconnect').checked,
      },
    };
    const saslPass = $('netSaslPass').value;
    if (saslPass) payload.saslPassword = saslPass;
    const srvPass = $('netServerPass').value;
    if (srvPass) payload.serverPassword = srvPass;

    post(payload);
    $('networkModal').classList.add('hidden');
  };

  // --- Settings & Updates Modal ---
  const populateFontPicker = (selected, filter = '') => {
    const sel = $('setFontFamily');
    const q = filter.trim().toLowerCase();
    const list = state.systemFonts.length
      ? state.systemFonts
      : [{ name: 'Geist Mono', mono: true, bundled: true }];
    const current = selected || 'Geist Mono';

    const bundled = [];
    const mono = [];
    const other = [];
    let matchedCurrent = false;
    for (const f of list) {
      if (q && !f.name.toLowerCase().includes(q) && f.name.toLowerCase() !== current.toLowerCase()) {
        continue;
      }
      if (f.name.toLowerCase() === current.toLowerCase()) matchedCurrent = true;
      if (f.bundled) bundled.push(f);
      else if (f.mono) mono.push(f);
      else other.push(f);
    }
    if (!matchedCurrent) bundled.push({ name: current, mono: true, bundled: false });

    sel.innerHTML = '';
    const addGroup = (label, items) => {
      if (!items.length) return;
      const g = document.createElement('optgroup');
      g.label = label;
      for (const f of items) {
        const opt = document.createElement('option');
        opt.value = f.name;
        opt.textContent = f.bundled ? `${f.name} (Bundled Default)` : f.name;
        g.appendChild(opt);
      }
      sel.appendChild(g);
    };
    addGroup('Bundled', bundled);
    addGroup('Installed Monospace', mono);
    addGroup('Other Installed Fonts', other);
    sel.value = current;
  };

  const updateFontPreview = () => {
    const pv = $('fontPreview');
    pv.style.fontFamily = cssFontStack($('setFontFamily').value);
    pv.style.fontSize = `${Math.max(10, Math.min(22, Number($('setFontSize').value) || 13))}px`;
  };

  const selectThemeCard = (theme, livePreview = false) => {
    state.pendingTheme = normalizeTheme(theme);
    document.querySelectorAll('.theme-card').forEach((c) => {
      c.classList.toggle('active', c.dataset.themePick === state.pendingTheme);
    });
    const polarityChanged = applyThemeAttr(state.pendingTheme);
    if (livePreview && polarityChanged) {
      renderFeed();
      renderMembers();
    }
  };

  const selectLayoutBtn = (layout, livePreview = false) => {
    state.pendingLayout = layout === 'cozy' ? 'cozy' : 'columns';
    document.querySelectorAll('.seg-btn[data-layout-pick]').forEach((b) => {
      const on = b.dataset.layoutPick === state.pendingLayout;
      b.classList.toggle('active', on);
      b.setAttribute('aria-checked', on ? 'true' : 'false');
    });
    if (livePreview) {
      state.previewLayout = state.pendingLayout;
      renderFeed();
    }
  };

  const closeSettingsModal = (revert = true) => {
    $('settingsModal').classList.add('hidden');
    if (revert) {
      const polarityChanged = applyThemeAttr((state.config.ui && state.config.ui.theme) || 'carbon');
      const layoutChanged = !!state.previewLayout;
      state.previewLayout = '';
      if (polarityChanged || layoutChanged) {
        renderFeed();
        if (polarityChanged) renderMembers();
      }
    }
  };

  const openSettingsModal = (tab = 'appearance') => {
    const ui = state.config.ui || {};
    state.previewLayout = '';
    selectThemeCard(ui.theme || 'carbon');
    selectLayoutBtn(ui.messageLayout === 'cozy' ? 'cozy' : 'columns', false);
    $('setFontFilter').value = '';
    populateFontPicker(ui.fontFamily || 'Geist Mono');
    $('setMonoUi').checked = !!ui.monoUi;
    $('setTimestamps').checked = ui.showTimestamps !== false;
    $('setSeconds').checked = !!ui.timestampSeconds;
    $('setJoinPart').checked = ui.showJoinPart !== false;
    $('setFontSize').value = String(ui.fontSize || 13);
    updateFontPreview();
    $('setNotifyMentions').checked = ui.notifyMentions !== false;
    $('setNotifyDm').checked = ui.notifyDm !== false;
    $('setStartWithWindows').checked = !!state.startWithWindows;
    $('setTray').checked = ui.minimizeToTray !== false;
    $('setHighlights').value = (ui.highlightWords || []).join(', ');
    $('setLogging').checked = ui.loggingEnabled !== false;
    const preloadVal = typeof ui.backlogPreloadLines === 'number' ? ui.backlogPreloadLines : 100;
    const preloadSel = $('setBacklogPreload');
    preloadSel.value = String(preloadVal);
    if (preloadSel.value !== String(preloadVal)) preloadSel.value = '100';
    $('setLogDirectory').value = ui.logDirectory || '';
    $('setLogDirectory').placeholder = state.defaultLogsDir || '%APPDATA%\\Nullex\\logs';
    $('setFallbackEncoding').value = ui.fallbackEncoding || 'windows-1252';
    $('setIgnores').value = (ui.ignoredNicks || []).join(', ');
    $('setAutoUpdate').checked = ui.autoCheckUpdates !== false;
    $('aboutInstallMode').textContent = `Install mode: ${state.installMode} \u00b7 SHA-256 verified updates`;
    $('aboutMeta').textContent = `Nullex v${state.version}\nEngine: Modern C++23 \u00b7 IOCP + Schannel TLS 1.3\nFont: Geist Mono (SIL OFL 1.1)\nWebView2 Runtime: ${state.webviewVersion || 'system'}\nPlatform: Windows 11 x64`;
    const notices = [state.license || 'MIT License'];
    if (state.fontLicense) notices.push('--- Geist Mono (SIL OFL 1.1) ---\n\n' + state.fontLicense);
    $('licenseText').textContent = notices.join('\n\n');

    switchSettingsTab(tab);
    $('settingsModal').classList.remove('hidden');
  };

  const switchSettingsTab = (name) => {
    document.querySelectorAll('.settings-tab').forEach((b) => b.classList.toggle('active', b.dataset.tab === name));
    document.querySelectorAll('.tab-pane').forEach((p) => p.classList.toggle('hidden', p.dataset.pane !== name));
    const sc = document.querySelector('.settings-content');
    if (sc) sc.scrollTop = 0;
  };

  const saveSettings = () => {
    state.previewLayout = '';
    const layout = state.pendingLayout === 'cozy' ? 'cozy' : 'columns';
    const ui = Object.assign({}, state.config.ui || {}, {
      theme: state.pendingTheme || 'carbon',
      messageLayout: layout,
      fontFamily: $('setFontFamily').value || 'Geist Mono',
      monoUi: $('setMonoUi').checked,
      compactMode: layout === 'columns',
      showTimestamps: $('setTimestamps').checked,
      timestampSeconds: $('setSeconds').checked,
      showJoinPart: $('setJoinPart').checked,
      fontSize: Number($('setFontSize').value) || 13,
      notifyMentions: $('setNotifyMentions').checked,
      notifyDm: $('setNotifyDm').checked,
      minimizeToTray: $('setTray').checked,
      highlightWords: $('setHighlights').value.split(',').map((s) => s.trim()).filter(Boolean),
      loggingEnabled: $('setLogging').checked,
      backlogPreloadLines: Number($('setBacklogPreload').value),
      logDirectory: $('setLogDirectory').value.trim(),
      fallbackEncoding: $('setFallbackEncoding').value || 'windows-1252',
      ignoredNicks: $('setIgnores').value.split(',').map((s) => s.trim()).filter(Boolean),
      autoCheckUpdates: $('setAutoUpdate').checked,
    });
    const startWithWindows = $('setStartWithWindows').checked;
    state.startWithWindows = startWithWindows;
    post({ type: 'saveUiConfig', ui, startWithWindows });
    $('settingsModal').classList.add('hidden');
    showToast('Settings saved');
  };

  const renderUpdateState = (u) => {
    state.update = u;
    if (u.state === 'checking') {
      $('aboutUpdateState').textContent = 'Checking GitHub Releases...';
      return;
    }
    if (u.state === 'error') {
      $('aboutUpdateState').textContent = `Update check failed: ${u.error || 'network error'}`;
      $('btnInstallUpdate').disabled = false;
      showToast(u.error || 'Update failed', 'error');
      return;
    }
    if (u.state === 'upToDate') {
      $('aboutUpdateState').textContent = `Up to date (v${u.current})`;
      $('btnSettingsInstallUpdate').classList.add('hidden');
      $('updateBanner').classList.add('hidden');
      $('btnUpdatePill').classList.add('hidden');
      return;
    }
    if (u.state === 'available') {
      $('aboutUpdateState').textContent = `Update available: v${u.latest} (current v${u.current})`;
      $('btnSettingsInstallUpdate').classList.remove('hidden');
      if (u.notes) {
        $('updateNotesBox').textContent = u.notes;
        $('updateNotesBox').classList.remove('hidden');
      }
      $('updatePillText').textContent = `v${u.latest} available`;
      $('btnUpdatePill').classList.remove('hidden');
      $('updateBannerText').textContent = `Nullex v${u.latest} is available`;
      $('updateNotesLink').onclick = (e) => {
        e.preventDefault();
        post({ type: 'openExternal', url: u.page });
      };
      if (!state.updateDismissed) $('updateBanner').classList.remove('hidden');
    }
  };

  // --- Context Menu ---
  const closeContextMenu = () => $('contextMenu').classList.add('hidden');
  const openContextMenu = (x, y, items) => {
    const menu = $('contextMenu');
    menu.innerHTML = '';
    for (const it of items) {
      if (it.sep) {
        menu.appendChild(el('div', 'ctx-sep'));
        continue;
      }
      const btn = el('button', `ctx-item${it.danger ? ' danger' : ''}`, it.label);
      btn.onclick = () => {
        closeContextMenu();
        it.action();
      };
      menu.appendChild(btn);
    }
    menu.classList.remove('hidden');
    const r = menu.getBoundingClientRect();
    menu.style.left = `${Math.min(x, window.innerWidth - r.width - 8)}px`;
    menu.style.top = `${Math.min(y, window.innerHeight - r.height - 8)}px`;
  };

  // --- Host Event Dispatcher ---
  const handleHostEvent = (ev) => {
    switch (ev.type) {
      case 'batch':
        for (const sub of ev.events || []) handleHostEvent(sub);
        break;
      case 'state':
        state.version = ev.version || state.version;
        state.webviewVersion = ev.webviewVersion || state.webviewVersion;
        state.installMode = ev.installMode || state.installMode;
        state.startWithWindows = !!ev.startWithWindows;
        state.defaultLogsDir = ev.defaultLogsDir || state.defaultLogsDir;
        state.activeLogsDir = ev.activeLogsDir || state.activeLogsDir;
        state.license = ev.license || state.license;
        state.fontLicense = ev.fontLicense || state.fontLicense;
        state.systemFonts = ev.systemFonts || state.systemFonts;
        state.config = ev.config || state.config;
        state.presets = ev.presets || state.presets;
        state.hasSecrets = ev.hasSecrets || {};
        $('footerVersion').textContent = `v${state.version}`;
        state.networks.clear();
        state.networkOrder = [];
        for (const n of ev.networks || []) {
          state.networks.set(n.net, n);
          state.networkOrder.push(n.net);
        }
        applyUiConfig();
        const hasActive = state.networks.has(state.activeNet);
        const nextNet = hasActive ? state.activeNet : (state.networkOrder[0] || '');
        const nextTarget = hasActive ? state.activeTarget : '*status';
        if (nextNet) {
          selectBuffer(nextNet, nextTarget);
        } else {
          saveActiveDraft();
          state.activeNet = '';
          state.activeTarget = '*status';
          restoreActiveDraft();
          renderSidebar();
          renderHeader();
        }
        if (!$('serverListModal').classList.contains('hidden')) renderServerList();
        break;
      case 'configUpdated':
        state.config = ev.config || state.config;
        if (ev.activeLogsDir) state.activeLogsDir = ev.activeLogsDir;
        applyUiConfig();
        renderFeed();
        renderMembers();
        break;
      case 'autostartState':
        state.startWithWindows = !!ev.enabled;
        break;
      case 'networkStatus': {
        const prev = state.networks.get(ev.net);
        const merged = Object.assign({}, prev || {}, ev);
        if (prev && prev.buffers && !ev.buffers) merged.buffers = prev.buffers;
        state.networks.set(ev.net, merged);
        if (!state.networkOrder.includes(ev.net)) state.networkOrder.push(ev.net);
        renderSidebar();
        if (ev.net === state.activeNet) {
          renderHeader();
          syncHistoryBarInPlace();
        }
        if (!$('serverListModal').classList.contains('hidden')) renderServerList();
        break;
      }
      case 'buffers': {
        const net = state.networks.get(ev.net);
        if (net) {
          net.buffers = ev.buffers || [];
          const stillExists = net.buffers.some((b) => b.name.toLowerCase() === state.activeTarget.toLowerCase());
          if (ev.net === state.activeNet && !stillExists) {
            state.drafts.delete(bufKey(ev.net, state.activeTarget));
            closeComplete();
            state.activeTarget = '*status';
            restoreActiveDraft();
            renderFeed();
          }
          renderSidebar();
          if (ev.net === state.activeNet) renderHeader();
        }
        break;
      }
      case 'entry':
        if (ev.entry) {
          appendEntryToFeed(ev.entry);
          const net = state.networks.get(ev.entry.net);
          if (net && net.buffers) {
            const b = net.buffers.find((x) => x.name.toLowerCase() === ev.entry.target.toLowerCase());
            if (b) {
              if (ev.entry.net === state.activeNet && ev.entry.target.toLowerCase() === state.activeTarget.toLowerCase()) {
                b.unread = 0;
                b.mentions = 0;
                post({ type: 'markRead', net: ev.entry.net, target: ev.entry.target });
              } else {
                b.unread = ev.unread || 0;
                b.mentions = ev.mentions || 0;
              }
              renderSidebar();
            }
          }
        }
        break;
      case 'messages': {
        const key = bufKey(ev.net, ev.target);
        const entries = ev.entries || [];
        state.messages.set(key, entries);
        const prevMeta = state.bufferMeta.get(key) || {};
        state.bufferMeta.set(key, {
          hasMoreHistory: !!ev.hasMoreHistory,
          oldestArchiveDate: ev.oldestArchiveDate || prevMeta.oldestArchiveDate || '',
          chathistorySupported: !!ev.chathistorySupported,
          cap: Math.min(50000, Math.max(4000, entries.length + 1000)),
        });
        if (
          state.pendingJump &&
          state.pendingJump.net === ev.net &&
          state.pendingJump.target.toLowerCase() === ev.target.toLowerCase()
        ) {
          state.pendingJump.awaitingHost = false;
        }
        if (ev.net === state.activeNet && ev.target.toLowerCase() === state.activeTarget.toLowerCase()) {
          renderFeed();
          renderHeader();
        }
        break;
      }
      case 'jumpResult': {
        if (
          state.pendingJump &&
          state.pendingJump.net === ev.net &&
          state.pendingJump.target.toLowerCase() === ev.target.toLowerCase()
        ) {
          const failedJump = state.pendingJump;
          state.pendingJump = null;
          if (ev.net === state.activeNet && ev.target.toLowerCase() === state.activeTarget.toLowerCase()) {
            const feed = $('messageFeed');
            const row = findMatchingRow(feed, failedJump);
            if (row) {
              scrollRowIntoFeed(feed, row, false);
            } else if (shouldHideEvent(failedJump)) {
              showToast('Join/part events are currently hidden in Settings');
            } else {
              showToast('Message could not be located in the active buffer view');
            }
          }
        }
        break;
      }
      case 'historyMeta': {
        const key = bufKey(ev.net, ev.target);
        const prevMeta = state.bufferMeta.get(key) || {};
        state.bufferMeta.set(key, {
          hasMoreHistory: !!ev.hasMoreHistory,
          oldestArchiveDate: ev.oldestArchiveDate || '',
          chathistorySupported: !!ev.chathistorySupported,
          cap: prevMeta.cap || 4000,
        });
        if (state.pendingHistoryAnchor && state.pendingHistoryAnchor.key === key) {
          state.pendingHistoryAnchor = null;
        }
        if (ev.net === state.activeNet && ev.target.toLowerCase() === state.activeTarget.toLowerCase()) {
          syncHistoryBarInPlace();
        }
        break;
      }
      case 'historyLoaded': {
        const key = bufKey(ev.net, ev.target);
        const cur = state.messages.get(key) || [];
        const loaded = ev.entries || [];
        if (!loaded.length) {
          showToast('No archived logs found for this buffer');
          break;
        }
        const seen = new Set(cur.map((e) => `${e.ts}:${e.sender}:${e.text}`));
        const prefix = loaded.filter((e) => !seen.has(`${e.ts}:${e.sender}:${e.text}`));
        state.messages.set(key, prefix.concat(cur));
        if (ev.net === state.activeNet && ev.target.toLowerCase() === state.activeTarget.toLowerCase()) {
          renderFeed();
        }
        showToast(`Loaded ${prefix.length} archived messages`);
        break;
      }
      case 'bufferCleared':
        state.messages.set(bufKey(ev.net, ev.target), []);
        if (ev.net === state.activeNet && ev.target.toLowerCase() === state.activeTarget.toLowerCase()) {
          renderFeed();
        }
        break;
      case 'members':
        state.members.set(bufKey(ev.net, ev.target), ev.members || []);
        if (ev.net === state.activeNet && ev.target.toLowerCase() === state.activeTarget.toLowerCase()) {
          renderMembers();
        }
        break;
      case 'selectBuffer':
        selectBuffer(ev.net, ev.target);
        break;
      case 'searchResults':
        if (ev.reqId !== state.searchReqId) break;
        renderSearchResults(ev.entries || []);
        break;
      case 'updateStatus':
        renderUpdateState(ev);
        break;
      case 'updateProgress': {
        $('updateProgressWrap').classList.remove('hidden');
        $('updateProgressLabel').classList.remove('hidden');
        $('btnInstallUpdate').disabled = true;
        const pct = ev.total > 0 ? Math.min(100, Math.round((ev.received * 100) / ev.total)) : 0;
        $('updateProgressBar').style.width = `${ev.phase === 'verifying' ? 100 : pct}%`;
        $('updateProgressLabel').textContent =
          ev.phase === 'verifying' ? 'Verifying SHA-256...' : `${fmtBytes(ev.received)} / ${fmtBytes(ev.total)}`;
        break;
      }
      case 'toast':
        // Re-enable any pending history button if a load produced 0 new entries.
        $('messageFeed').querySelectorAll('.history-btn:disabled').forEach((b) => { b.disabled = false; });
        state.pendingHistoryAnchor = null;
        showToast(ev.text || '', ev.level || 'info');
        break;
    }
  };

  const renderSearchResults = (entries) => {
    const box = $('searchResults');
    box.innerHTML = '';
    state.searchHits = entries;
    state.searchIdx = -1;
    if (!entries.length) {
      box.appendChild(el('div', 'muted small', 'No matching messages found.'));
      return;
    }
    const query = $('searchInput').value.trim();
    entries.forEach((e, idx) => {
      const row = el('div', 'search-hit');
      row.appendChild(el('span', 'search-hit-ts mono muted', formatSearchTime(e.ts)));
      const tgt = el('span', 'search-hit-target mono muted', `${e.target}`);
      tgt.title = e.target;
      row.appendChild(tgt);
      const nick = el('span', 'search-hit-nick mono', e.sender || 'system');
      nick.style.color = getNickColor(e.color);
      nick.title = e.sender || 'system';
      row.appendChild(nick);
      const txt = el('span', 'search-hit-text');
      appendMarkedText(txt, e.text || '', query);
      txt.title = normalizeSearchText(e.text || '');
      row.appendChild(txt);
      row.onclick = () => jumpToSearchResult(e, idx);
      box.appendChild(row);
    });
  };

  // --- Resizable Panes ---
  const wireResizer = (resizerId, cssVar, minW, maxW, fromRight) => {
    const r = $(resizerId);
    r.onpointerdown = (e) => {
      e.preventDefault();
      r.classList.add('dragging');
      r.setPointerCapture(e.pointerId);
      const onMove = (me) => {
        const w = fromRight ? window.innerWidth - me.clientX : me.clientX;
        const clamped = Math.max(minW, Math.min(maxW, Math.round(w)));
        document.documentElement.style.setProperty(cssVar, `${clamped}px`);
      };
      const onUp = () => {
        r.classList.remove('dragging');
        r.onpointermove = null;
        r.onpointerup = null;
      };
      r.onpointermove = onMove;
      r.onpointerup = onUp;
    };
  };

  // --- Wire Event Listeners ---
  const wireEvents = () => {
    if (window.chrome && window.chrome.webview) {
      window.chrome.webview.addEventListener('message', (e) => handleHostEvent(e.data));
    }

    $('btnAddNet').onclick = () => openNetworkModal(null);
    $('btnServerList').onclick = openServerListModal;
    $('btnServerListAdd').onclick = () => openNetworkModal(null);
    $('serverListFilter').oninput = renderServerList;
    $('btnConnectAll').onclick = () => {
      for (const n of state.config.networks || []) {
        const live = state.networks.get(n.id);
        if (!live || live.state === 'disconnected' || live.state === 'reconnecting') {
          post({ type: 'connect', net: n.id });
        }
      }
    };
    $('serverListModal').onclick = (e) => {
      if (e.target === $('serverListModal')) $('serverListModal').classList.add('hidden');
    };
    $('btnHeroAdd').onclick = () => openNetworkModal(null);
    $('btnHeroConnect').onclick = () => state.activeNet && post({ type: 'connect', net: state.activeNet });
    $('btnSettings').onclick = () => openSettingsModal('appearance');
    $('btnPalette').onclick = openPalette;
    $('btnToggleSidebar').onclick = () => {
      state.sidebarVisible = !state.sidebarVisible;
      updateShellGrid();
    };
    $('btnToggleMembers').onclick = () => {
      state.membersVisible = !state.membersVisible;
      updateShellGrid();
    };
    $('btnConnBadge').onclick = () => {
      const net = state.networks.get(state.activeNet);
      if (!net) return;
      if (net.state === 'connected' || net.state === 'connecting' || net.state === 'registering') {
        post({ type: 'disconnect', net: state.activeNet });
      } else {
        post({ type: 'connect', net: state.activeNet });
      }
    };
    $('btnLoadHistory').onclick = () => requestLoadHistory(false);
    $('btnLoadHistory').oncontextmenu = (e) => {
      e.preventDefault();
      if (!state.activeNet || state.activeTarget === '*status') return;
      const meta = state.bufferMeta.get(bufKey(state.activeNet, state.activeTarget)) || {};
      const allLabel = meta.oldestArchiveDate
        ? `Load entire backlog (since ${meta.oldestArchiveDate})`
        : 'Load entire backlog';
      openContextMenu(e.clientX, e.clientY, [
        { label: 'Load 300 older messages', action: () => requestLoadHistory(false) },
        { label: allLabel, action: () => requestLoadHistory(true) },
        { sep: true },
        { label: 'Open logs folder', action: () => post({ type: 'openLogsFolder', path: '' }) },
        { label: 'Backlog & log settings...', action: () => openSettingsModal('logging') },
      ]);
    };
    $('btnOpenLogsDir').onclick = () => {
      post({ type: 'openLogsFolder', path: $('setLogDirectory').value.trim() });
    };
    $('btnSearch').onclick = () =>
      $('searchDrawer').classList.contains('hidden') ? openSearchDrawer() : closeSearchDrawer();
    $('btnCloseSearch').onclick = closeSearchDrawer;
    $('searchInput').oninput = () => {
      clearTimeout(searchTimer);
      searchTimer = setTimeout(() => {
        searchTimer = null;
        runSearch();
      }, 140);
    };
    $('searchInput').onkeydown = (e) => {
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        closeSearchDrawer();
      } else if (e.key === 'ArrowDown') {
        if (!state.searchHits.length) return;
        e.preventDefault();
        const next = (state.searchIdx + 1) % state.searchHits.length;
        jumpToSearchResult(state.searchHits[next], next);
      } else if (e.key === 'ArrowUp') {
        if (!state.searchHits.length) return;
        e.preventDefault();
        const prev = state.searchIdx <= 0 ? state.searchHits.length - 1 : state.searchIdx - 1;
        jumpToSearchResult(state.searchHits[prev], prev);
      } else if (e.key === 'Enter') {
        e.preventDefault();
        if (searchTimer) {
          clearTimeout(searchTimer);
          searchTimer = null;
          runSearch();
        } else if (state.searchHits.length) {
          const idx = state.searchIdx >= 0 ? state.searchIdx : 0;
          jumpToSearchResult(state.searchHits[idx], idx);
        }
      }
    };
    $('searchScope').onchange = runSearch;
    $('membersFilter').oninput = renderMembers;

    $('btnSend').onclick = sendComposer;
    $('btnJumpLatest').onclick = () => {
      const feed = $('messageFeed');
      state.programmaticJumpUntil = 0;
      feed.scrollTop = feed.scrollHeight;
      state.stickToBottom = true;
      $('btnJumpLatest').classList.add('hidden');
    };
    $('messageFeed').onscroll = () => {
      const f = $('messageFeed');
      const nearBottom = f.scrollHeight - f.scrollTop - f.clientHeight < 32;
      if (performance.now() < state.programmaticJumpUntil && !state.stickToBottom) return;
      state.stickToBottom = nearBottom;
      if (state.stickToBottom) $('btnJumpLatest').classList.add('hidden');
    };

    const input = $('composerInput');
    input.oninput = () => {
      resizeComposer();
      saveActiveDraft();
      if (state.complete.open) closeComplete();
    };
    input.onkeydown = (e) => {
      if (state.complete.open) {
        if (e.key === 'ArrowDown') {
          e.preventDefault();
          state.complete.idx = (state.complete.idx + 1) % state.complete.items.length;
          renderCompletePopup();
          return;
        }
        if (e.key === 'ArrowUp') {
          e.preventDefault();
          state.complete.idx = (state.complete.idx - 1 + state.complete.items.length) % state.complete.items.length;
          renderCompletePopup();
          return;
        }
        if (e.key === 'Tab' || e.key === 'Enter') {
          e.preventDefault();
          const chosen = state.complete.items[state.complete.idx];
          applyCompletion(chosen.insert, state.complete.start, state.complete.end);
          closeComplete();
          return;
        }
        if (e.key === 'Escape') {
          e.preventDefault();
          closeComplete();
          return;
        }
      }

      if (e.key === 'Tab') {
        e.preventDefault();
        triggerTabComplete();
      } else if (e.key === 'Enter' && !e.shiftKey) {
        e.preventDefault();
        sendComposer();
      } else if (e.key === 'ArrowUp' && input.selectionStart === 0) {
        const h = state.history.get(bufKey(state.activeNet, state.activeTarget));
        if (h && h.idx > 0) {
          e.preventDefault();
          h.idx -= 1;
          input.value = h.items[h.idx];
          saveActiveDraft();
          resizeComposer();
        }
      } else if (e.key === 'ArrowDown' && input.selectionStart === input.value.length) {
        const h = state.history.get(bufKey(state.activeNet, state.activeTarget));
        if (h && h.idx < h.items.length) {
          e.preventDefault();
          h.idx += 1;
          input.value = h.idx < h.items.length ? h.items[h.idx] : '';
          saveActiveDraft();
          resizeComposer();
        }
      }
    };

    // Modals, palette, updates
    document.querySelectorAll('.modal-close').forEach((b) => {
      b.onclick = () => {
        if (b.dataset.close === 'settingsModal') closeSettingsModal(true);
        else $(b.dataset.close).classList.add('hidden');
      };
    });
    $('settingsModal').onclick = (e) => {
      if (e.target === $('settingsModal')) closeSettingsModal(true);
    };
    document.querySelectorAll('.theme-card').forEach((c) => {
      c.onclick = () => selectThemeCard(c.dataset.themePick, true);
    });
    document.querySelectorAll('.seg-btn[data-layout-pick]').forEach((b) => {
      b.onclick = () => selectLayoutBtn(b.dataset.layoutPick, true);
    });
    document.querySelectorAll('.settings-tab').forEach((b) => {
      b.onclick = () => switchSettingsTab(b.dataset.tab);
    });
    document.querySelectorAll('.ext-link').forEach((a) => {
      a.onclick = (e) => {
        e.preventDefault();
        post({ type: 'openExternal', url: a.getAttribute('href') });
      };
    });
    $('btnSaveNet').onclick = () => saveNetworkModal(false);
    $('btnSaveConnectNet').onclick = () => saveNetworkModal(true);
    $('btnDeleteNet').onclick = () => {
      const id = $('netId').value;
      if (id) post({ type: 'removeNetwork', net: id });
      $('networkModal').classList.add('hidden');
    };
    $('btnSaveSettings').onclick = saveSettings;
    $('setFontFilter').oninput = () => {
      populateFontPicker($('setFontFamily').value, $('setFontFilter').value);
      updateFontPreview();
    };
    $('setFontFamily').onchange = updateFontPreview;
    $('setFontSize').oninput = updateFontPreview;
    $('btnCheckUpdateNow').onclick = () => post({ type: 'checkUpdate' });
    $('btnInstallUpdate').onclick = () => post({ type: 'installUpdate' });
    $('btnSettingsInstallUpdate').onclick = () => {
      closeSettingsModal(true);
      $('updateBanner').classList.remove('hidden');
      post({ type: 'installUpdate' });
    };
    $('btnUpdatePill').onclick = () => {
      state.updateDismissed = false;
      $('updateBanner').classList.remove('hidden');
    };
    $('btnDismissUpdate').onclick = () => {
      state.updateDismissed = true;
      $('updateBanner').classList.add('hidden');
    };

    $('paletteBackdrop').onclick = (e) => {
      if (e.target === $('paletteBackdrop')) closePalette();
    };
    $('paletteInput').oninput = renderPalette;
    $('paletteInput').onkeydown = (e) => {
      const list = state.palette.items;
      if (e.key === 'Escape') { closePalette(); return; }
      if (!list.length) return;
      if (e.key === 'ArrowDown') {
        e.preventDefault();
        state.palette.idx = (state.palette.idx + 1) % list.length;
      } else if (e.key === 'ArrowUp') {
        e.preventDefault();
        state.palette.idx = (state.palette.idx - 1 + list.length) % list.length;
      } else if (e.key === 'Enter') {
        e.preventDefault();
        const chosen = list[state.palette.idx];
        closePalette();
        chosen.run();
        return;
      }
      document.querySelectorAll('.palette-item').forEach((n, i) => n.classList.toggle('active', i === state.palette.idx));
    };

    // Global keyboard shortcuts
    window.addEventListener('keydown', (e) => {
      if (e.ctrlKey && e.key.toLowerCase() === 'k') { e.preventDefault(); openPalette(); }
      else if (e.ctrlKey && e.key.toLowerCase() === 'f') { e.preventDefault(); openSearchDrawer(); }
      else if (e.ctrlKey && e.key.toLowerCase() === 'b') { e.preventDefault(); $('btnToggleSidebar').click(); }
      else if (e.ctrlKey && e.key.toLowerCase() === 'm') { e.preventDefault(); $('btnToggleMembers').click(); }
      else if (e.ctrlKey && e.key === ',') { e.preventDefault(); openSettingsModal('appearance'); }
      else if (e.ctrlKey && e.key.toLowerCase() === 'n') { e.preventDefault(); openNetworkModal(null); }
      else if (e.ctrlKey && e.key.toLowerCase() === 'l') { e.preventDefault(); openServerListModal(); }
      else if (e.ctrlKey && !e.altKey && !e.shiftKey && (e.code === 'KeyQ' || e.key.toLowerCase() === 'q')) {
        e.preventDefault();
        post({ type: 'quitApp' });
      }
      else if (e.altKey && (e.key === 'ArrowUp' || e.key === 'ArrowDown')) {
        e.preventDefault();
        const flat = [];
        for (const id of state.networkOrder) {
          const n = state.networks.get(id);
          for (const b of (n && n.buffers) || []) flat.push({ id, name: b.name });
        }
        const cur = flat.findIndex((x) => x.id === state.activeNet && x.name.toLowerCase() === state.activeTarget.toLowerCase());
        if (flat.length && cur >= 0) {
          const next = (cur + (e.key === 'ArrowDown' ? 1 : -1) + flat.length) % flat.length;
          selectBuffer(flat[next].id, flat[next].name);
        }
      } else if (e.key === 'Escape') {
        closeContextMenu();
        closeComplete();
        closePalette();
        if (!$('networkModal').classList.contains('hidden')) {
          $('networkModal').classList.add('hidden');
        } else if (!$('serverListModal').classList.contains('hidden')) {
          $('serverListModal').classList.add('hidden');
        } else if (!$('settingsModal').classList.contains('hidden')) {
          closeSettingsModal(true);
        } else if (!$('searchDrawer').classList.contains('hidden')) {
          closeSearchDrawer();
        }
      }
    });

    window.addEventListener('click', closeContextMenu);
    wireResizer('resizerLeft', '--sidebar-w', 180, 420, false);
    wireResizer('resizerRight', '--members-w', 160, 360, true);
  };

  wireEvents();
  post({ type: 'init' });
})();
