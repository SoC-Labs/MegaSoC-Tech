//-----------------------------------------------------------------------------
// MegaSoC Interrupt synchronizer
// A joint work commissioned on behalf of SoC Labs, under Arm Academic Access license.
//
// Contributors
//
// Daniel Newbrook (d.newbrook@soton.ac.uk)
// 
// Copyright � 2021-4, SoC Labs (www.soclabs.org)
//-----------------------------------------------------------------------------
// Purpose:
//  Synchronize interrupts to input clock. Needed as GIC has no internal synchronizers
//-----------------------------------------------------------------------------
// Modules instantiated:
//  none


module megasoc_irq_sync #(
    parameter NUM_SPIS=240
    )(
        input wire  CLK,
        input wire  RESETn,
        input wire [NUM_SPIS-1:0]   SPI_i,
        output reg [NUM_SPIS-1:0]   SPI_o
);

// Two-stage (double-flop) synchronizer for the GIC-400 SPI inputs.
// GIC-400 does not synchronize its IRQS inputs (DDI0471B: "all inputs must be
// synchronous to CLK"). Today CPU_CLK is tied to SYS_CLK in
// megasoc_tech_wrapper.sv, so the second stage only adds one CPU_CLK cycle of
// interrupt latency. It is kept so the path stays safe once CPU_CLK comes from
// the planned PLL and is no longer the same clock as the peripheral interrupt
// sources.
// Level interrupts only: a pulse source shorter than a CPU_CLK period needs a
// pulse/handshake synchronizer at the source instead.
// History: added during an X-on-read investigation of GICD_ISPENDR; that
// symptom was caused by floating EXP_IRQs (fixed separately) and this stage
// did not change it.
reg [NUM_SPIS-1:0] SPI_meta;

always @(posedge CLK or negedge RESETn) begin
    if(~RESETn) begin
        SPI_meta <= {NUM_SPIS{1'b0}};
        SPI_o    <= {NUM_SPIS{1'b0}};
    end else begin
        SPI_meta <= SPI_i;
        SPI_o    <= SPI_meta;
    end
end
endmodule
