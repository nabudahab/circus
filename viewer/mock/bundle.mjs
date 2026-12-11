// A hand-made view bundle (`circus-view/1`) for developing the viewer without
// the engine: a small SoC (core, ROM, UART) with one system page and one
// register page of the core. Source lines are looked up in the RTL text so the
// two cannot drift apart.

const files = {
  'rtl/soc.sv': `module soc (
  input  logic clk,
  input  logic rst_n,
  output logic uart_tx
);
  logic [31:0] imem_addr, imem_rdata;
  logic        uart_we;
  logic [7:0]  uart_wdata;

  core u_core (
    .clk(clk), .rst_n(rst_n),
    .imem_addr(imem_addr), .imem_rdata(imem_rdata),
    .uart_we(uart_we), .uart_wdata(uart_wdata)
  );

  rom u_rom (.addr(imem_addr), .data(imem_rdata));

  uart u_uart (
    .clk(clk), .rst_n(rst_n),
    .we(uart_we), .wdata(uart_wdata), .tx(uart_tx)
  );
endmodule
`,
  'rtl/core.sv': `module core (
  input  logic        clk,
  input  logic        rst_n,
  output logic [31:0] imem_addr,
  input  logic [31:0] imem_rdata,
  output logic        uart_we,
  output logic [7:0]  uart_wdata
);
  logic [31:0] pc_q, pc_next, pc_plus4, jump_target, instr_q;
  logic        is_jump;

  // Fetch: the PC register and the next-PC mux.
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) pc_q <= 32'h0;
    else        pc_q <= pc_next;
  end

  assign pc_plus4    = pc_q + 32'h4;
  assign jump_target = pc_q + {20'h0, instr_q[31:20]};
  assign is_jump     = instr_q[6:0] == 7'h6f;

  always_comb begin
    if (is_jump) pc_next = jump_target;
    else         pc_next = pc_plus4;
  end

  assign imem_addr = pc_q;

  // Instruction register.
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) instr_q <= 32'h13;
    else        instr_q <= imem_rdata;
  end

  // Stores go to the UART.
  assign uart_we    = instr_q[6:0] == 7'h23;
  assign uart_wdata = instr_q[27:20];
endmodule
`,
  'rtl/rom.sv': `module rom (
  input  logic [31:0] addr,
  output logic [31:0] data
);
  logic [31:0] mem [0:63];
  initial $readmemh("prog.hex", mem);  // 16 words; the rest stay x
  assign data = mem[addr[7:2]];
endmodule
`,
  'rtl/uart.sv': `module uart (
  input  logic       clk,
  input  logic       rst_n,
  input  logic       we,
  input  logic [7:0] wdata,
  output logic       tx
);
  logic [7:0] tx_q;
  logic       busy_q;
  logic [3:0] baud_cnt;

  // tx_q has no reset: it is x until the first write.
  always_ff @(posedge clk) begin
    if (we) tx_q <= wdata;
  end

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n)  busy_q <= 1'b0;
    else if (we) busy_q <= 1'b1;
  end

  assign tx = busy_q ? tx_q[0] : 1'b1;
endmodule
`,
};

function src(file, needle, nth = 0) {
  const lines = files[file].split('\n');
  let seen = 0;
  for (let i = 0; i < lines.length; i++) {
    if (lines[i].includes(needle)) { if (seen === nth) return { file, line: i + 1 }; seen++; }
  }
  throw new Error(`mock bundle: "${needle}" not in ${file}`);
}

const sig = (name, bits) => (bits ? { sig: name, bits } : { sig: name });
const c = (text) => ({ const: text });
const op = (name, ...args) => ({ op: name, args });
const notRst = op('not', sig('rst_n'));

const graph = {
  schema: 'circus-impl-graph/1',
  top: 'soc',
  files,
  modules: {
    soc: {
      source: { file: 'rtl/soc.sv', line: 1, end_line: 22 },
      ports: [
        { name: 'clk', dir: 'in', width: 1, source: src('rtl/soc.sv', 'input  logic clk') },
        { name: 'rst_n', dir: 'in', width: 1, source: src('rtl/soc.sv', 'input  logic rst_n') },
        { name: 'uart_tx', dir: 'out', width: 1, source: src('rtl/soc.sv', 'output logic uart_tx') },
      ],
      signals: [
        { name: 'imem_addr', width: 32, source: src('rtl/soc.sv', 'imem_addr, imem_rdata;') },
        { name: 'imem_rdata', width: 32, source: src('rtl/soc.sv', 'imem_addr, imem_rdata;') },
        { name: 'uart_we', width: 1, source: src('rtl/soc.sv', 'uart_we;') },
        { name: 'uart_wdata', width: 8, source: src('rtl/soc.sv', 'uart_wdata;') },
      ],
      registers: [],
      assignments: [],
      instances: [
        {
          name: 'u_core', module: 'core', source: src('rtl/soc.sv', 'core u_core'),
          connections: [
            { port: 'clk', expr: sig('clk'), sources: ['clk'] },
            { port: 'rst_n', expr: sig('rst_n'), sources: ['rst_n'] },
            { port: 'imem_addr', expr: sig('imem_addr'), sources: ['imem_addr'] },
            { port: 'imem_rdata', expr: sig('imem_rdata'), sources: ['imem_rdata'] },
            { port: 'uart_we', expr: sig('uart_we'), sources: ['uart_we'] },
            { port: 'uart_wdata', expr: sig('uart_wdata'), sources: ['uart_wdata'] },
          ],
        },
        {
          name: 'u_rom', module: 'rom', source: src('rtl/soc.sv', 'rom u_rom'),
          connections: [
            { port: 'addr', expr: sig('imem_addr'), sources: ['imem_addr'] },
            { port: 'data', expr: sig('imem_rdata'), sources: ['imem_rdata'] },
          ],
        },
        {
          name: 'u_uart', module: 'uart', source: src('rtl/soc.sv', 'uart u_uart'),
          connections: [
            { port: 'clk', expr: sig('clk'), sources: ['clk'] },
            { port: 'rst_n', expr: sig('rst_n'), sources: ['rst_n'] },
            { port: 'we', expr: sig('uart_we'), sources: ['uart_we'] },
            { port: 'wdata', expr: sig('uart_wdata'), sources: ['uart_wdata'] },
            { port: 'tx', expr: sig('uart_tx'), sources: ['uart_tx'] },
          ],
        },
      ],
    },
    core: {
      source: { file: 'rtl/core.sv', line: 1, end_line: 38 },
      ports: [
        { name: 'clk', dir: 'in', width: 1, source: src('rtl/core.sv', 'clk,') },
        { name: 'rst_n', dir: 'in', width: 1, source: src('rtl/core.sv', 'rst_n,') },
        { name: 'imem_addr', dir: 'out', width: 32, source: src('rtl/core.sv', 'imem_addr,') },
        { name: 'imem_rdata', dir: 'in', width: 32, source: src('rtl/core.sv', 'imem_rdata,') },
        { name: 'uart_we', dir: 'out', width: 1, source: src('rtl/core.sv', 'uart_we,') },
        { name: 'uart_wdata', dir: 'out', width: 8, source: src('rtl/core.sv', 'uart_wdata') },
      ],
      signals: ['pc_q', 'pc_next', 'pc_plus4', 'jump_target', 'instr_q'].map((n) => ({ name: n, width: 32, source: src('rtl/core.sv', 'logic [31:0] pc_q') }))
        .concat([{ name: 'is_jump', width: 1, source: src('rtl/core.sv', 'is_jump;') }]),
      registers: [
        { signal: 'pc_q', clock: 'clk', edge: 'pos', reset: { signal: 'rst_n', active: 'low', kind: 'async', value: "32'h0" }, source: src('rtl/core.sv', 'always_ff', 0) },
        { signal: 'instr_q', clock: 'clk', edge: 'pos', reset: { signal: 'rst_n', active: 'low', kind: 'async', value: "32'h13" }, source: src('rtl/core.sv', 'always_ff', 1) },
      ],
      assignments: [
        { id: 'core#1', target: 'pc_q', bits: null, kind: 'seq', reset: true, sources: ['rst_n'], conditions: [{ expr: notRst, taken: true }], rhs: c("32'h0"), source: src('rtl/core.sv', "pc_q <= 32'h0"), text: "pc_q <= 32'h0;" },
        { id: 'core#2', target: 'pc_q', bits: null, kind: 'seq', reset: false, sources: ['pc_next', 'rst_n'], conditions: [{ expr: notRst, taken: false }], rhs: sig('pc_next'), source: src('rtl/core.sv', 'pc_q <= pc_next'), text: 'pc_q <= pc_next;' },
        { id: 'core#3', target: 'pc_plus4', bits: null, kind: 'comb', reset: false, sources: ['pc_q'], conditions: [], rhs: op('add', sig('pc_q'), c("32'h4")), source: src('rtl/core.sv', 'assign pc_plus4'), text: "assign pc_plus4 = pc_q + 32'h4;" },
        { id: 'core#4', target: 'jump_target', bits: null, kind: 'comb', reset: false, sources: ['pc_q', 'instr_q'], conditions: [], rhs: op('add', sig('pc_q'), op('concat', c("20'h0"), sig('instr_q', [31, 20]))), source: src('rtl/core.sv', 'assign jump_target'), text: "assign jump_target = pc_q + {20'h0, instr_q[31:20]};" },
        { id: 'core#5', target: 'is_jump', bits: null, kind: 'comb', reset: false, sources: ['instr_q'], conditions: [], rhs: op('eq', sig('instr_q', [6, 0]), c("7'h6f")), source: src('rtl/core.sv', 'assign is_jump'), text: "assign is_jump = instr_q[6:0] == 7'h6f;" },
        { id: 'core#6', target: 'pc_next', bits: null, kind: 'comb', reset: false, sources: ['jump_target', 'is_jump'], conditions: [{ expr: sig('is_jump'), taken: true }], rhs: sig('jump_target'), source: src('rtl/core.sv', 'pc_next = jump_target'), text: 'pc_next = jump_target;' },
        { id: 'core#7', target: 'pc_next', bits: null, kind: 'comb', reset: false, sources: ['pc_plus4', 'is_jump'], conditions: [{ expr: sig('is_jump'), taken: false }], rhs: sig('pc_plus4'), source: src('rtl/core.sv', 'pc_next = pc_plus4'), text: 'pc_next = pc_plus4;' },
        { id: 'core#8', target: 'imem_addr', bits: null, kind: 'comb', reset: false, sources: ['pc_q'], conditions: [], rhs: sig('pc_q'), source: src('rtl/core.sv', 'assign imem_addr'), text: 'assign imem_addr = pc_q;' },
        { id: 'core#9', target: 'instr_q', bits: null, kind: 'seq', reset: true, sources: ['rst_n'], conditions: [{ expr: notRst, taken: true }], rhs: c("32'h13"), source: src('rtl/core.sv', "instr_q <= 32'h13"), text: "instr_q <= 32'h13;" },
        { id: 'core#10', target: 'instr_q', bits: null, kind: 'seq', reset: false, sources: ['imem_rdata', 'rst_n'], conditions: [{ expr: notRst, taken: false }], rhs: sig('imem_rdata'), source: src('rtl/core.sv', 'instr_q <= imem_rdata'), text: 'instr_q <= imem_rdata;' },
        { id: 'core#11', target: 'uart_we', bits: null, kind: 'comb', reset: false, sources: ['instr_q'], conditions: [], rhs: op('eq', sig('instr_q', [6, 0]), c("7'h23")), source: src('rtl/core.sv', 'assign uart_we'), text: "assign uart_we = instr_q[6:0] == 7'h23;" },
        { id: 'core#12', target: 'uart_wdata', bits: null, kind: 'comb', reset: false, sources: ['instr_q'], conditions: [], rhs: sig('instr_q', [27, 20]), source: src('rtl/core.sv', 'assign uart_wdata'), text: 'assign uart_wdata = instr_q[27:20];' },
      ],
      instances: [],
    },
    rom: {
      source: { file: 'rtl/rom.sv', line: 1, end_line: 8 },
      ports: [
        { name: 'addr', dir: 'in', width: 32, source: src('rtl/rom.sv', 'addr,') },
        { name: 'data', dir: 'out', width: 32, source: src('rtl/rom.sv', 'data') },
      ],
      signals: [{ name: 'mem', width: 32, source: src('rtl/rom.sv', 'logic [31:0] mem') }],
      registers: [],
      assignments: [
        { id: 'rom#1', target: 'data', bits: null, kind: 'comb', reset: false, sources: ['addr', 'mem'], conditions: [], rhs: { op: 'opaque', text: 'mem[addr[7:2]]', sources: ['addr', 'mem'] }, source: src('rtl/rom.sv', 'assign data'), text: 'assign data = mem[addr[7:2]];' },
      ],
      instances: [],
    },
    uart: {
      source: { file: 'rtl/uart.sv', line: 1, end_line: 23 },
      ports: [
        { name: 'clk', dir: 'in', width: 1, source: src('rtl/uart.sv', 'clk,') },
        { name: 'rst_n', dir: 'in', width: 1, source: src('rtl/uart.sv', 'rst_n,') },
        { name: 'we', dir: 'in', width: 1, source: src('rtl/uart.sv', 'we,') },
        { name: 'wdata', dir: 'in', width: 8, source: src('rtl/uart.sv', 'wdata,') },
        { name: 'tx', dir: 'out', width: 1, source: src('rtl/uart.sv', 'output logic       tx') },
      ],
      signals: [
        { name: 'tx_q', width: 8, source: src('rtl/uart.sv', 'logic [7:0] tx_q') },
        { name: 'busy_q', width: 1, source: src('rtl/uart.sv', 'busy_q;') },
        { name: 'baud_cnt', width: 4, source: src('rtl/uart.sv', 'baud_cnt;') },
      ],
      registers: [
        { signal: 'tx_q', clock: 'clk', edge: 'pos', reset: null, source: src('rtl/uart.sv', 'always_ff', 0) },
        { signal: 'busy_q', clock: 'clk', edge: 'pos', reset: { signal: 'rst_n', active: 'low', kind: 'async', value: "1'b0" }, source: src('rtl/uart.sv', 'always_ff', 1) },
      ],
      assignments: [
        { id: 'uart#1', target: 'tx_q', bits: null, kind: 'seq', reset: false, sources: ['wdata', 'we'], conditions: [{ expr: sig('we'), taken: true }], rhs: sig('wdata'), source: src('rtl/uart.sv', 'tx_q <= wdata'), text: 'tx_q <= wdata;' },
        { id: 'uart#2', target: 'busy_q', bits: null, kind: 'seq', reset: true, sources: ['rst_n'], conditions: [{ expr: notRst, taken: true }], rhs: c("1'b0"), source: src('rtl/uart.sv', "busy_q <= 1'b0"), text: "busy_q <= 1'b0;" },
        { id: 'uart#3', target: 'busy_q', bits: null, kind: 'seq', reset: false, sources: ['rst_n', 'we'], conditions: [{ expr: notRst, taken: false }, { expr: sig('we'), taken: true }], rhs: c("1'b1"), source: src('rtl/uart.sv', "busy_q <= 1'b1"), text: "busy_q <= 1'b1;" },
        { id: 'uart#4', target: 'tx', bits: null, kind: 'comb', reset: false, sources: ['busy_q', 'tx_q'], conditions: [{ expr: sig('busy_q'), taken: true }], rhs: sig('tx_q', [0, 0]), source: src('rtl/uart.sv', 'assign tx'), text: "assign tx = busy_q ? tx_q[0] : 1'b1;" },
        { id: 'uart#5', target: 'tx', bits: null, kind: 'comb', reset: false, sources: ['busy_q'], conditions: [{ expr: sig('busy_q'), taken: false }], rhs: c("1'b1"), source: src('rtl/uart.sv', 'assign tx'), text: "assign tx = busy_q ? tx_q[0] : 1'b1;" },
      ],
      instances: [],
    },
  },
};

const SOC = 'diagrams/soc.drawio', CORE = 'diagrams/core.drawio';

const diagrams = {
  schema: 'circus-diagram/1',
  pages: [
    {
      file: SOC, page: 'soc', page_id: 's1', module: 'soc', level: 'system', width: 1040, height: 500,
      blocks: [
        { id: 'p_clk', kind: 'port', label: 'clk / rst_n', rtl: ['clk', 'rst_n'], module: null, x: 30, y: 200, w: 120, h: 44, parent: null, style: {} },
        { id: 'core', kind: 'module', label: 'Core<br>fetch + issue', rtl: ['u_core'], module: 'core', x: 220, y: 110, w: 230, h: 210, parent: null, style: {} },
        { id: 'rom', kind: 'module', label: 'Instruction ROM', rtl: ['u_rom'], module: 'rom', x: 560, y: 50, w: 210, h: 130, parent: null, style: {} },
        { id: 'uart', kind: 'module', label: 'UART', rtl: ['u_uart'], module: 'uart', x: 560, y: 250, w: 210, h: 130, parent: null, style: {} },
        { id: 'p_tx', kind: 'port', label: 'uart_tx', rtl: ['uart_tx'], module: null, x: 880, y: 296, w: 120, h: 44, parent: null, style: {} },
        { id: 'n_mem', kind: 'omit', label: 'Omitted: ROM contents', rtl: ['u_rom.mem'], reason: 'The program comes from prog.hex and is not part of the structure.', module: null, x: 220, y: 380, w: 230, h: 84, parent: null, style: {} },
      ],
      edges: [
        { id: 'e_clk', source: 'p_clk', target: 'core', rtl: [], points: [[150, 222], [220, 222]], label: '' },
        { id: 'e_clk_uart', source: 'p_clk', target: 'uart', rtl: [], points: [[150, 234], [180, 234], [180, 350], [560, 350]], label: '' },
        { id: 'e_iaddr', source: 'core', target: 'rom', rtl: [], points: [[450, 150], [560, 150]], label: 'imem_addr' },
        { id: 'e_idata', source: 'rom', target: 'core', rtl: [], points: [[560, 84], [500, 84], [500, 128], [450, 128]], label: 'imem_rdata' },
        { id: 'e_uart', source: 'core', target: 'uart', rtl: [], points: [[450, 290], [560, 290]], label: 'uart' },
        { id: 'e_tx', source: 'uart', target: 'p_tx', rtl: [], points: [[770, 318], [880, 318]], label: 'tx' },
      ],
      omissions: [{ id: 'n_mem', rtl: ['u_rom.mem'], reason: 'The program comes from prog.hex and is not part of the structure.' }],
      decorations: [
        { id: 't_title', label: 'SoC', x: 30, y: 40, w: 0, h: 0, style: { text: '' } },
      ],
    },
    {
      file: CORE, page: 'fetch', page_id: 'c1', module: 'core', level: 'register', width: 1080, height: 600,
      blocks: [
        { id: 'mux', kind: 'mux', label: 'next', rtl: ['pc_next'], module: null, x: 360, y: 200, w: 40, h: 110, parent: null, style: {} },
        { id: 'pc', kind: 'reg', label: 'PC', rtl: ['pc_q'], module: null, x: 470, y: 195, w: 32, h: 120, parent: null, style: {} },
        { id: 'plus4', kind: 'add', label: '+4', rtl: ['pc_plus4'], module: null, x: 600, y: 210, w: 56, h: 90, parent: null, style: {} },
        { id: 'jt', kind: 'alu', label: 'target', rtl: ['jump_target'], module: null, x: 600, y: 360, w: 60, h: 96, parent: null, style: {} },
        { id: 'p_imem', kind: 'port', label: 'Instruction memory', rtl: ['imem_addr', 'imem_rdata'], module: null, x: 860, y: 60, w: 170, h: 44, parent: null, style: {} },
        { id: 'ir', kind: 'bar', label: 'IR', rtl: ['instr_q'], module: null, x: 860, y: 170, w: 30, h: 200, parent: null, style: {} },
        { id: 'dec', kind: 'logic', label: 'jump?', rtl: ['is_jump'], module: null, x: 720, y: 440, w: 80, h: 44, parent: null, style: {} },
        { id: 'st', kind: 'logic', label: 'store?', rtl: ['uart_we', 'uart_wdata', 'uart_wdata_q'], module: null, x: 940, y: 440, w: 90, h: 44, parent: null, style: {} },
        { id: 'p_uart', kind: 'port', label: 'UART write', rtl: ['uart_we', 'uart_wdata'], module: null, x: 925, y: 536, w: 120, h: 40, parent: null, style: {} },
        { id: 'n_dbg', kind: 'omit', label: 'Omitted: reset tree', rtl: ['rst_n'], reason: 'Reset fans out to every register; drawn on the SoC page instead.', module: null, x: 40, y: 430, w: 230, h: 84, parent: null, style: {} },
      ],
      edges: [
        { id: 'e_mux_pc', source: 'mux', target: 'pc', rtl: [], points: [[400, 255], [470, 255]], label: '' },
        { id: 'e_pc_p4', source: 'pc', target: 'plus4', rtl: [], points: [[502, 255], [560, 255], [560, 232], [600, 232]], label: '' },
        { id: 'e_pc_jt', source: 'pc', target: 'jt', rtl: [], points: [[502, 255], [560, 255], [560, 380], [600, 380]], label: '' },
        { id: 'e_pc_imem', source: 'pc', target: 'p_imem', rtl: [], points: [[502, 255], [560, 255], [560, 82], [860, 82]], label: 'imem_addr' },
        { id: 'e_p4_mux', source: 'plus4', target: 'mux', rtl: [], points: [[656, 255], [720, 255], [720, 160], [320, 160], [320, 230], [360, 230]], label: '' },
        { id: 'e_jt_mux', source: 'jt', target: 'mux', rtl: [], points: [[660, 408], [690, 408], [690, 530], [320, 530], [320, 282], [360, 282]], label: '' },
        { id: 'e_imem_ir', source: 'p_imem', target: 'ir', rtl: [], points: [[945, 104], [945, 140], [875, 140], [875, 170]], label: 'imem_rdata' },
        { id: 'e_ir_jt', source: 'ir', target: 'jt', rtl: [], points: [[860, 300], [780, 300], [780, 420], [660, 420]], label: '' },
        { id: 'e_ir_dec', source: 'ir', target: 'dec', rtl: [], points: [[875, 370], [875, 400], [760, 400], [760, 440]], label: '' },
        { id: 'e_dec_mux', source: 'dec', target: 'mux', rtl: [], points: [[720, 462], [380, 462], [380, 298]], label: 'sel' },
        { id: 'e_ir_st', source: 'ir', target: 'st', rtl: [], points: [[890, 300], [985, 300], [985, 440]], label: '' },
        { id: 'e_st_uart', source: 'st', target: 'p_uart', rtl: [], points: [[985, 484], [985, 536]], label: '' },
      ],
      omissions: [{ id: 'n_dbg', rtl: ['rst_n'], reason: 'Reset fans out to every register; drawn on the SoC page instead.' }],
      decorations: [
        { id: 'r_if', label: 'Fetch', x: 300, y: 130, w: 400, h: 420, style: {} },
        { id: 'r_id', label: 'Decode', x: 708, y: 130, w: 350, h: 380, style: {} },
      ],
    },
  ],
};

const check = {
  schema: 'circus-check/1',
  bindings: {
    [SOC + '#soc']: {
      blocks: {
        p_clk: { signals: ['clk', 'rst_n'] },
        core: { instance: 'u_core', module: 'core' },
        rom: { instance: 'u_rom', module: 'rom' },
        uart: { instance: 'u_uart', module: 'uart' },
        p_tx: { signals: ['uart_tx'] },
      },
      edges: {
        e_clk: { from: 'clk', to: 'u_core.clk' },
        e_clk_uart: { from: 'clk', to: 'u_uart.clk' },
        e_iaddr: { from: 'u_core.imem_addr', to: 'u_rom.addr' },
        e_idata: { from: 'u_rom.data', to: 'u_core.imem_rdata' },
        e_uart: { from: 'u_core.uart', to: 'u_uart.wdata' },
        e_tx: { from: 'u_uart.tx', to: 'uart_tx' },
      },
    },
    [CORE + '#fetch']: {
      blocks: {
        mux: { signals: ['pc_next'] },
        pc: { signals: ['pc_q'] },
        plus4: { signals: ['pc_plus4'] },
        jt: { signals: ['jump_target'] },
        p_imem: { signals: ['imem_addr', 'imem_rdata'] },
        ir: { signals: ['instr_q'] },
        dec: { signals: ['is_jump'] },
        st: { signals: ['uart_we', 'uart_wdata'] },
        p_uart: { signals: ['uart_we', 'uart_wdata'] },
      },
      edges: {
        e_mux_pc: { from: 'pc_next', to: 'pc_q' },
        e_pc_p4: { from: 'pc_q', to: 'pc_plus4' },
        e_pc_jt: { from: 'pc_q', to: 'jump_target' },
        e_pc_imem: { from: 'pc_q', to: 'imem_addr' },
        e_p4_mux: { from: 'pc_plus4', to: 'pc_next' },
        e_jt_mux: { from: 'jump_target', to: 'pc_next' },
        e_imem_ir: { from: 'imem_rdata', to: 'instr_q' },
        e_ir_jt: { from: 'instr_q', to: 'jump_target' },
        e_ir_dec: { from: 'instr_q', to: 'is_jump' },
        e_dec_mux: { from: 'is_jump', to: 'pc_next' },
        e_ir_st: { from: 'instr_q', to: 'uart_we' },
        e_st_uart: { from: 'uart_we', to: 'uart_we' },
      },
    },
  },
  findings: [
    { rule: 'unbound', file: CORE, page: 'fetch', element: 'st', message: 'uart_wdata_q does not exist in module core', rtl: ['uart_wdata_q'], source: src('rtl/core.sv', 'assign uart_wdata') },
    { rule: 'crossing', file: SOC, page: 'soc', element: 'e_tx', message: 'uart_tx leaves the clk domain for an asynchronous pin with no block of kind sync on the edge', rtl: ['u_uart.tx', 'uart_tx'], source: src('rtl/soc.sv', '.tx(uart_tx)') },
  ],
  not_checked: [
    { rule: 'width', page: 'soc', reason: 'u_core.uart is a plain-port bundle with no declared interface type' },
  ],
};

export const bundle = { schema: 'circus-view/1', graph, diagrams, check, manifest: { top: 'soc' } };

