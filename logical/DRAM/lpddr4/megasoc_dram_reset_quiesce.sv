//-----------------------------------------------------------------------------
// MegaSoC DRAM quiesce before a warm reset (LPDDR4 subsystem)
// A joint work commissioned on behalf of SoC Labs, under Arm Academic Access license.
//
// Copyright (C) 2026, SoC Labs (www.soclabs.org)
//-----------------------------------------------------------------------------
// Why (MEGASOC-DMA350-015, 2026-12-01): a warm reset (SWRESET, watchdog,
// debug) used to hit the LPDDR4 subsystem on one asynchronous edge while
// DRAM traffic could be running. The DRAM then saw CKE fall in the middle of
// a command before RESET_n (JEDEC power-down timing errors in simulation), and
// the PHY databook does not define its pin states for that case. The vendor's
// documented way to stop the DRAM safely while running is: block the AXI
// ports, wait until they are idle, enter self-refresh. This block does that
// in hardware before the reset controller applies the warm reset:
//
//   IDLE   --quiesce_req, DRAM channels both in RUN-->  DRAIN
//   IDLE   --quiesce_req, otherwise (DRAM off, in low power, or changing)--> ACK
//   DRAIN  block new AR/AW/W bursts at DRAM_AXI; wait until nothing is outstanding
//   WSYS   wait until the AXI-port channel is idle (QACTIVE low, no QDENY)
//   QSYS   Q-channel request on the AXI-port channel; accept -> WDDRC, deny -> WSYS
//   WDDRC  wait until any QDENY on the controller channel has cleared, then
//          BACKOFF cycles
//   QDDRC  Q-channel request on the controller channel (self-refresh);
//          accept -> ACK, deny -> WDDRC
//   ACK    quiesce_ack=1 until the reset controller drops quiesce_req
//   HOLD   keep blocking until the warm reset is seen (sys_resetn LOW) ...
//   INRST  ... and released (sys_resetn HIGH) -> IDLE (transparent again)
//
// Denials (2026-12-02): the controller channel can refuse the self-refresh
// request when it comes just after the last traffic. The first version gave
// up on one denial, so the warm reset still hit the DRAM with CKE high (seen
// in dma350_warm_reset_tests at both resets). A denial is now retried: the
// request is dropped, and made again once QDENY has cleared and BACKOFF
// cycles have passed.
//   AXI-port channel: QACTIVE is real port activity, so each request is also
//   only made once it is low.
//   Controller channel: QACTIVE is NOT used. The controller core's cactive
//   means "not in self-refresh" (high the whole time the DRAM runs; found
//   2026-10-15, and why megasoc_DRAM_power_control masks it), so waiting for
//   it to fall would never end (v2 of this block, 2026-12-02 run).
//
// Backstop: TIMEOUT cycles from leaving IDLE without reaching ACK goes
// straight to ACK and sets the sticky stat_timeout (the DRAM was NOT put in
// self-refresh). stat_deny is sticky and only records that at least one
// denial was retried. Both are cleared only by power-on reset. A warm reset is
// therefore delayed by at most TIMEOUT cycles and never blocked.
//
// The PHY-side half of the fix is in lpddr4_subsystem/rtl/phy_reset_ctrl.v:
// the PHY Reset bit now resets to 1, so the warm reset reaches the PHY as
// Reset asserted with PwrOk low (the PHY's defined cold reset, I/O bumps
// forced inactive) instead of PwrOk removed with Reset deasserted.
//
// Q-channels: this block sits between the DRAM power domain's Q-channel
// controller (PPU side, ppu_*) and the two megasoc_lpi_qchannel_adapter
// instances (dev_*). In IDLE it is a wire. While it owns the channels the
// PPU side sees QACCEPTn=1, QDENY=0 (a request it makes meanwhile simply
// waits; after the reset the adapters start from its QREQn level, so the PPU
// handshake stays consistent). QACTIVE always passes through.
//
// AXI blocking: AR, AW and the first beat of a W burst are gated, and only
// between transactions: a request or beat already presented to the bridge
// (VALID high, not yet accepted) is never withdrawn. R and B always flow.
// While blocking:
//   - an AW is let through if write data has already been sent ahead of its
//     address (wbal > 0), so such writes complete;
//   - W beats are let through if a W burst is part-way through, or if an
//     accepted AW is still owed its data (wbal < 0);
//   - a new W burst with no accepted AW is held (a slave may wait for AW
//     before accepting W). Without this, a master could send new write data
//     after the drain and then have its AW let through by the rule above
//     (seen at the watchdog reset in dma350_warm_reset_tests, 2026-12-02).
//
// Clocks/resets: clk = SYS_CLK (same as the reset controller, the PPU side
// and DRAM_AXI's NIC side). por_resetn = SYS_RESETn (power-on only: the
// block must survive the warm reset it is preparing). dev_*_qacceptn/qdeny
// come from DDR_CLK flops and are synchronised here.
//-----------------------------------------------------------------------------

module megasoc_dram_reset_quiesce #(
    // SYS_CLK cycles from leaving IDLE to ACK: drain, idle waits, both
    // handshakes and any retries. Must cover the controller's idle delay
    // before it reports QACTIVE low; 65536 is about 655 us at 100 MHz and is
    // only reached if the DRAM side never goes idle.
    parameter int unsigned TIMEOUT = 65536,
    // SYS_CLK cycles in WDDRC before each controller-channel request
    parameter int unsigned BACKOFF = 64,
    parameter int unsigned CNT_W   = 8       // outstanding-transaction counter width
)(
    input  wire  clk,
    input  wire  por_resetn,

    // Reset controller handshake
    input  wire  quiesce_req,
    output wire  quiesce_ack,
    input  wire  sys_resetn,          // SYS_RESETn_int: the warm reset as applied

    // Q-channels, PPU side (SYS_CLK)
    input  wire  ppu_sys_qreqn,
    output wire  ppu_sys_qacceptn,
    output wire  ppu_sys_qdeny,
    output wire  ppu_sys_qactive,
    input  wire  ppu_ddrc_qreqn,
    output wire  ppu_ddrc_qacceptn,
    output wire  ppu_ddrc_qdeny,
    output wire  ppu_ddrc_qactive,

    // Q-channels, adapter side (qacceptn/qdeny from DDR_CLK flops)
    output wire  dev_sys_qreqn,
    input  wire  dev_sys_qacceptn,
    input  wire  dev_sys_qdeny,
    input  wire  dev_sys_qactive,
    output wire  dev_ddrc_qreqn,
    input  wire  dev_ddrc_qacceptn,
    input  wire  dev_ddrc_qdeny,
    input  wire  dev_ddrc_qactive,

    // DRAM_AXI between the NIC (s_*) and the async bridge (m_*), SYS_CLK
    input  wire  s_arvalid,
    output wire  s_arready,
    output wire  m_arvalid,
    input  wire  m_arready,
    input  wire  s_awvalid,
    output wire  s_awready,
    output wire  m_awvalid,
    input  wire  m_awready,
    input  wire  s_wvalid,
    output wire  s_wready,
    output wire  m_wvalid,
    input  wire  m_wready,
    input  wire  wlast,
    input  wire  rvalid,  input wire rready, input wire rlast,
    input  wire  bvalid,  input wire bready,

    // Status (sticky until power-on reset) and debug
    output reg   stat_timeout,
    output reg   stat_deny,
    output wire  stat_active            // this block owns the DRAM channels
);

localparam [3:0] S_IDLE  = 4'd0,
                 S_DRAIN = 4'd1,
                 S_QSYS  = 4'd2,
                 S_QDDRC = 4'd3,
                 S_ACK   = 4'd4,
                 S_HOLD  = 4'd5,
                 S_INRST = 4'd6,
                 S_WSYS  = 4'd7,
                 S_WDDRC = 4'd8;

reg  [3:0]  state;
reg         owned;                       // sequence running (blocking, channels taken)
reg  [$clog2(TIMEOUT+1)-1:0] tmo;
reg  [$clog2(BACKOFF+1)-1:0] bo;         // WDDRC back-off count

// ---- synchronise the adapter outputs (DDR_CLK flops)
// (QACTIVE is cactive straight from the controller, DDR_CLK: synchronised
// here; the PPU side gets it unsynchronised as before. Only sys_act is used
// by the sequencer; ddrc_act is kept for the bench monitor.)
reg  [1:0]  sys_acc_s, sys_deny_s, ddrc_acc_s, ddrc_deny_s, sys_act_s, ddrc_act_s;
always @(posedge clk or negedge por_resetn)
  if (!por_resetn) begin
    sys_acc_s  <= 2'b11; sys_deny_s  <= 2'b00;
    ddrc_acc_s <= 2'b11; ddrc_deny_s <= 2'b00;
    sys_act_s  <= 2'b11; ddrc_act_s  <= 2'b11;
  end else begin
    sys_acc_s  <= {sys_acc_s[0],  dev_sys_qacceptn};
    sys_deny_s <= {sys_deny_s[0], dev_sys_qdeny};
    ddrc_acc_s <= {ddrc_acc_s[0], dev_ddrc_qacceptn};
    ddrc_deny_s<= {ddrc_deny_s[0],dev_ddrc_qdeny};
    sys_act_s  <= {sys_act_s[0],  dev_sys_qactive};
    ddrc_act_s <= {ddrc_act_s[0], dev_ddrc_qactive};
  end
wire sys_acc   = sys_acc_s[1],   sys_deny  = sys_deny_s[1];
wire ddrc_acc  = ddrc_acc_s[1],  ddrc_deny = ddrc_deny_s[1];
wire sys_act   = sys_act_s[1];
/* verilator lint_off UNUSED */
wire ddrc_act  = ddrc_act_s[1];         // bench monitor only, see above
/* verilator lint_on UNUSED */

// ---- AXI gating
wire block = owned;
reg  ar_pend, aw_pend, w_pend;           // VALID shown to the bridge, not yet accepted
reg  [CNT_W-1:0] rd_out, wr_out;         // accepted AR without last R / AW without B
reg  signed [CNT_W:0] wbal;              // WLASTs ahead of AWs (>0: data before address)
reg  w_mid;                              // a W burst has started but not ended

wire ar_open = !block || ar_pend;
wire aw_open = !block || aw_pend || (wbal > 0);
assign m_arvalid = s_arvalid & ar_open;
assign s_arready = m_arready & ar_open;
assign m_awvalid = s_awvalid & aw_open;
assign s_awready = m_awready & aw_open;
wire w_open  = !block || w_mid || w_pend || (wbal < 0);
assign m_wvalid  = s_wvalid & w_open;
assign s_wready  = m_wready & w_open;

wire ar_hs = m_arvalid & m_arready;
wire aw_hs = m_awvalid & m_awready;
wire r_end = rvalid & rready & rlast;
wire b_hs  = bvalid & bready;
wire w_hs  = m_wvalid & m_wready;
wire wl_hs = w_hs & wlast;

always @(posedge clk or negedge por_resetn)
  if (!por_resetn) begin
    ar_pend <= 1'b0; aw_pend <= 1'b0; w_pend <= 1'b0;
    rd_out  <= '0;   wr_out  <= '0;  wbal <= '0; w_mid <= 1'b0;
  end else if (!sys_resetn) begin        // the NIC and the bridge are being reset too
    ar_pend <= 1'b0; aw_pend <= 1'b0; w_pend <= 1'b0;
    rd_out  <= '0;   wr_out  <= '0;  wbal <= '0; w_mid <= 1'b0;
  end else begin
    ar_pend <= m_arvalid & ~m_arready;
    aw_pend <= m_awvalid & ~m_awready;
    w_pend  <= m_wvalid  & ~m_wready;
    rd_out  <= rd_out + CNT_W'(ar_hs) - CNT_W'(r_end);
    wr_out  <= wr_out + CNT_W'(aw_hs) - CNT_W'(b_hs);
    wbal    <= wbal + $signed({{CNT_W{1'b0}}, wl_hs}) - $signed({{CNT_W{1'b0}}, aw_hs});
    if (wl_hs)     w_mid <= 1'b0;
    else if (w_hs) w_mid <= 1'b1;
  end

wire drained = (rd_out == '0) && (wr_out == '0) && (wbal == 0) && !w_mid &&
               !m_arvalid && !m_awvalid && !m_wvalid;

// ---- Q-channels
wire chans_run = ppu_sys_qreqn && ppu_ddrc_qreqn && sys_acc && ddrc_acc &&
                 !sys_deny && !ddrc_deny;

reg  req_sys, req_ddrc;                  // this block's own requests (active high)
assign dev_sys_qreqn  = owned ? ~req_sys  : ppu_sys_qreqn;
assign dev_ddrc_qreqn = owned ? ~req_ddrc : ppu_ddrc_qreqn;
assign ppu_sys_qacceptn  = owned ? 1'b1 : dev_sys_qacceptn;
assign ppu_sys_qdeny     = owned ? 1'b0 : dev_sys_qdeny;
assign ppu_ddrc_qacceptn = owned ? 1'b1 : dev_ddrc_qacceptn;
assign ppu_ddrc_qdeny    = owned ? 1'b0 : dev_ddrc_qdeny;
assign ppu_sys_qactive   = dev_sys_qactive;
assign ppu_ddrc_qactive  = dev_ddrc_qactive;

// ---- sequencer
wire tmo_hit = (tmo == TIMEOUT[$bits(tmo)-1:0]);

always @(posedge clk or negedge por_resetn)
  if (!por_resetn) begin
    state <= S_IDLE; owned <= 1'b0; req_sys <= 1'b0; req_ddrc <= 1'b0;
    tmo <= '0; bo <= '0; stat_timeout <= 1'b0; stat_deny <= 1'b0;
  end else begin
    if (state == S_WDDRC) begin
      if (bo != BACKOFF[$bits(bo)-1:0]) bo <= bo + 1'b1;
    end else
      bo <= '0;

    if (state == S_DRAIN || state == S_WSYS  || state == S_QSYS ||
        state == S_WDDRC || state == S_QDDRC) begin
      if (!tmo_hit) tmo <= tmo + 1'b1;
    end else
      tmo <= '0;

    case (state)
      S_IDLE:
        if (quiesce_req) begin
          if (chans_run) begin owned <= 1'b1; state <= S_DRAIN; end
          else           state <= S_ACK;      // DRAM off / low power / mid-change
        end
      S_DRAIN:
        if (tmo_hit)      begin stat_timeout <= 1'b1; state <= S_ACK; end
        else if (drained) state <= S_WSYS;
      S_WSYS:                            // request only once idle and any deny has cleared
        if (tmo_hit)      begin stat_timeout <= 1'b1; state <= S_ACK; end
        else if (!sys_act && !sys_deny && sys_acc)
                          begin req_sys <= 1'b1;      state <= S_QSYS; end
      S_QSYS:
        if (tmo_hit)       begin stat_timeout <= 1'b1; state <= S_ACK; end
        else if (sys_deny) begin stat_deny <= 1'b1; req_sys <= 1'b0; state <= S_WSYS; end
        else if (!sys_acc) state <= S_WDDRC;
      S_WDDRC:
        if (tmo_hit)      begin stat_timeout <= 1'b1; state <= S_ACK; end
        else if (!ddrc_deny && ddrc_acc && (bo == BACKOFF[$bits(bo)-1:0]))
                          begin req_ddrc <= 1'b1;     state <= S_QDDRC; end
      S_QDDRC:
        if (tmo_hit)        begin stat_timeout <= 1'b1; state <= S_ACK; end
        else if (ddrc_deny) begin stat_deny <= 1'b1; req_ddrc <= 1'b0; state <= S_WDDRC; end
        else if (!ddrc_acc) state <= S_ACK;
      S_ACK:
        if (!quiesce_req) state <= S_HOLD;
      S_HOLD:
        if (!sys_resetn) state <= S_INRST;
      S_INRST:
        if (sys_resetn) begin
          state <= S_IDLE; owned <= 1'b0; req_sys <= 1'b0; req_ddrc <= 1'b0;
        end
      default: state <= S_IDLE;
    endcase
  end

assign quiesce_ack = (state == S_ACK);
assign stat_active = owned;

endmodule
