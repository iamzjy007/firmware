"""Produce a reviewable purchasing worksheet without overwriting the EDA BOM.

Candidate numbers were looked up on 2026-11-11. Inventory is intentionally not
copied into this worksheet because it changes between quotation and purchase.
"""
import csv
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# Reference-specific candidates.  A catalogue match is not a statement that
# stock or a substitute's land pattern has been approved for production.
CANDIDATES = {
    'mainboard': {
        'SW3': ('C431540','MSK12C02','EXACT_MPN','Low-profile side slide; 50mA control circuit only, never substitute as a direct 2A battery switch. Verify sample travel/contact states before enclosure tooling.'),
        'U12': ('C131941','TPS22918DBVR','EXACT_MPN','2A system load switch, SOT23-6; after USB/battery merge. Do not substitute an ordinary LDO or different pinout.'),
        'U13': ('C2866750','TMUX1511PWR','EXACT_MPN','TSSOP-14 powered-off protected four-channel UART/control isolation; do not replace with ordinary 74HC4066.'),
        'U14': ('C5446','XC6206P332MR-G','EXACT_MPN','Always-on 3.3V RTC regulator; preserve 3.3V output variant and low standby current.'),
        'Q2': ('C52895','BSS138','EXACT_MPN','N-channel battery ADC isolation. Pin1=G, pin2=S on MCU side, pin3=D on divider side; not AO3401A P-channel.'),
        'U3': ('C702311', 'TPS651851RSLR', 'EXACT_MPN', 'Keep TI part; no blind drop-in replacement.'),
        'U8': ('C2913202', 'ESP32-S3-WROOM-1-N16R8', 'EXACT_MPN', 'Do not change flash/PSRAM option without firmware review.'),
        'U6': ('C2856837', 'FPC-05FB-40PH20', 'DRAWING_MATCH_PANEL_SAMPLE_PENDING', 'Custom v2 land pattern checked against manufacturer Rev A drawing; 40p 0.5mm dual contact, 0.30mm FPC, 2mm high. Sample insertion/pin1 continuity still required.'),
        'U5': ('C5446', 'XC6206P332MR-G', 'CATALOGUE_MATCH', '3.3V SOT-23-3; exact output-voltage variant now explicit.'),
        'R37': ('', '0R 0402', 'GENERIC_SPEC_ALLOWED', 'Back-side VGL isolation link; fit for normal operation. Factory may hand-solder this single bottom component.'),
        'U2': ('C255606', 'PCA9535PW,118', 'CATALOGUE_MATCH', 'Verify manufacturer suffix and footprint; domestic UMW PCA9535PW is only a candidate.'),
        'U7': ('C7440', 'PCF8563T/5,518', 'CATALOGUE_MATCH', 'SOIC-8 RTC; verify oscillator/INT behaviour if substituted.'),
        'U9': ('C84681', 'CH340C', 'CATALOGUE_MATCH', 'Check exact package drawing against footprint.'),
        'U11': ('C16581', 'TP4056-42-ESOP8', 'CATALOGUE_MATCH', 'Exposed pad 9 must be GND; compare thermal pad dimensions.'),
        'J9': ('C719027', 'DM3D-SF', 'EXACT_MPN', 'Check the -SF suffix and card insertion direction.'),
        'SW1': ('C231329', 'B3U-1000P', 'EXACT_MPN', 'No-boss, top-actuated type.'),
        'SW2': ('C231329', 'B3U-1000P', 'EXACT_MPN', 'No-boss, top-actuated type.'),
        'C20': ('C48543588', 'TCC0805X7R103K500DTM', 'CATALOGUE_MATCH', '10nF 50V X7R 0805; check stock at order time.'),
        'C25': ('C48543588', 'TCC0805X7R103K500DTM', 'CATALOGUE_MATCH', '10nF 50V X7R 0805; check stock at order time.'),
        'C27': ('C2762602', 'CL21B225KBYNNNE', 'CATALOGUE_MATCH', '2.2uF 50V X7R 0805; check DC-bias effective capacitance.'),
        'C33': ('C2762602', 'CL21B225KBYNNNE', 'CATALOGUE_MATCH', '2.2uF 50V X7R 0805; check DC-bias effective capacitance.'),
        'C29': ('C277502', 'AC0805KRX7R9BB104', 'CATALOGUE_MATCH', '100nF 50V X7R 0805.'),
        'C30': ('C277502', 'AC0805KRX7R9BB104', 'CATALOGUE_MATCH', '100nF 50V X7R 0805.'),
        'R21': ('C2907061', 'FRC0603F6803TS', 'CATALOGUE_MATCH', '680k 1% 0603; check voltage rating.'),
        'R22': ('C114660', 'RC0603FR-07150KL', 'CATALOGUE_MATCH', '150k 1% 0603.'),
        'R24': ('C4013510', 'RN731JTTD3702F50', 'CATALOGUE_MATCH', '37.0k 1% 0603; VGH feedback value must stay exact.'),
        'J5': ('C295747', 'S2B-PH-SM4-TB(LF)(SN)', 'DRAWING_MATCH', 'Side-entry polarized PH2.0. Match PHR-2 housing and compatible PH crimp terminals. Pin1=GND, pin2=BAT+. No Molex KK/XH cable.'),
        'J8': ('C495261', 'B6B-PH-K-S-GW', 'DRAWING_CHECK', 'Six-pin PH header candidate; compare PCB hole diameter and outline before approval.'),
        'C44': ('C86038', 'GRM21BR71A106KE51L', 'CATALOGUE_MATCH', '10uF 10V X7R 0805; check working voltage and DC-bias capacity.'),
        'R34': ('C25819', '0603WAF4702T5E', 'CATALOGUE_MATCH', '47k 1% 0603; same candidate as inherited R26-R29.'),
        'R35': ('C25819', '0603WAF4702T5E', 'CATALOGUE_MATCH', '47k 1% 0603; same candidate as inherited R26-R29.'),
        'R36': ('C25819', '0603WAF4702T5E', 'CATALOGUE_MATCH', '47k 1% 0603; same candidate as inherited R26-R29.'),
        'L1': ('C222947', 'NRS5040T4R7NMGK', 'CATALOGUE_MATCH', 'Keep original 4.7uH 4.9x4.9mm inductor; catalogue 3.1A rated, 3.3A saturation, 29mOhm.'),
        'L2': ('C92959', 'NRS4018T2R2MDGJ', 'CATALOGUE_MATCH', 'Keep original 2.2uH 4x4mm inductor; catalogue 2.2A rated, 3A saturation, 42mOhm.'),
    },
    'touchboard': {
        'U1': ('C2652106', 'CAP1206-1-SL-TR', 'EXACT_MPN', 'Factory to confirm live stock before ordering; preserve -1 address option.'),
        'J1': ('C495261', 'B6B-PH-K-S-GW', 'DRAWING_CHECK', 'Same six-pin connector family as mainboard J8; compare footprint drawing.'),
        'R1': ('C23162', '0603WAF4701T5E', 'CATALOGUE_MATCH', '4.7k 1% 0603.'),
        'R2': ('C23162', '0603WAF4701T5E', 'CATALOGUE_MATCH', '4.7k 1% 0603.'),
        'R3': ('C23162', '0603WAF4701T5E', 'CATALOGUE_MATCH', '4.7k 1% 0603.'),
    },
}

rows = []
for board in ('mainboard', 'touchboard'):
    with (ROOT / board / 'assembly_bom.csv').open(encoding='utf-8-sig', newline='') as f:
        for item in csv.DictReader(f):
            ref = item['Reference']
            code, mpn, state, note = CANDIDATES.get(board, {}).get(
                ref, ('', '', 'INHERITED_RECHECK', 'Check inherited part number against value, rating, package and live stock.'))
            if state=='INHERITED_RECHECK' and ref.startswith(('R','C')):
                state='GENERIC_SPEC_ALLOWED'
                note='Factory may select stocked parts under FACTORY_BOM_SPEC.md; same value/package and minimum rating required. Inherited LCSC is a reference, not an approved purchase SKU.'
            rows.append({
                'Board': board, 'Reference': ref, 'Value': item['Value'],
                'Footprint': item['Footprint'],
                'Inherited_LCSC_unverified': item['Inherited_LCSC_NOT_REVERIFIED'],
                'Candidate_LCSC': code, 'Candidate_MPN': mpn,
                'Review_state': state, 'Review_note': note,
            })

with (ROOT / 'PROCUREMENT_CANDIDATES.csv').open('w', encoding='utf-8-sig', newline='') as f:
    writer = csv.DictWriter(f, fieldnames=list(rows[0]))
    writer.writeheader()
    writer.writerows(rows)
print(f'Wrote {len(rows)} populated-component review rows')
