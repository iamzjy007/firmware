"""Nominal concept diagrams; not manufacturing CAD or supplier quotations."""
from pathlib import Path
import json
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib import font_manager
from matplotlib.patches import FancyBboxPatch, Rectangle
import numpy as np

ROOT=Path(__file__).resolve().parent
OUT=ROOT/'assets'
OUT.mkdir(exist_ok=True)
font='/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc'
font_manager.fontManager.addfont(font)
plt.rcParams['font.family']=font_manager.FontProperties(fname=font).get_name()
plt.rcParams.update({'axes.unicode_minus':False,'svg.fonttype':'path','font.size':11})
BG='#f6f2eb'; INK='#282a2a'; MID='#696963'; ACC='#79533c'; PAPER='#e9e8e1'
plt.rcParams['text.color']=INK
def rect(ax,x,y,w,h,fc,ec=INK,r=0):
    p=FancyBboxPatch((x,y),w,h,boxstyle=f'round,pad=0,rounding_size={r}',facecolor=fc,edgecolor=ec,lw=1) if r else Rectangle((x,y),w,h,facecolor=fc,edgecolor=ec,lw=1)
    ax.add_patch(p)
def save(fig,name):
    for ext in ['png','svg']:
        fig.savefig(OUT/f'{name}.{ext}',dpi=180,facecolor=BG)
    plt.close(fig)

fig=plt.figure(figsize=(15,8),facecolor=BG)
fig.text(.045,.95,'栖页10.3 · 大陆教会读经版',fontsize=23,weight='bold')
fig.text(.045,.903,'名义布局与木饰分层｜设计输入，非加工图｜单位 mm',fontsize=12,color=MID)
ax=fig.add_axes([.035,.12,.32,.73]);ax.set_aspect('equal');ax.set_xlim(-18,220);ax.set_ylim(272,-17);ax.axis('off')
rect(ax,0,0,202,244,'#454442',r=7)
rect(ax,22.375,13,157.25,209.66,PAPER,ec='#99978e',r=1)
ax.text(101,105,'有效显示区\n157.25 × 209.66',ha='center',va='center',fontsize=12)
ax.text(101,140,'玻璃偏置与 FPC\n须按真实屏签样',ha='center',fontsize=10,color=MID)
for x in (8,194):
    for y in (30,214):
        ax.add_patch(plt.Circle((x,y),2,fill=False,color='#d3cbbc',lw=1))
for x,label in [(75,'←'),(101,'查经'),(127,'≡')]:
    ax.text(x,234,label,ha='center',va='center',fontsize=7,color='#d3cbbc')
ax.annotate('',(202,-8),(0,-8),arrowprops={'arrowstyle':'<->','color':ACC})
ax.text(101,-10,'202',ha='center',va='bottom',color=ACC)
ax.annotate('',(-10,244),(-10,0),arrowprops={'arrowstyle':'<->','color':ACC})
ax.text(-13,122,'244',rotation=90,ha='center',va='center',color=ACC)
ax.text(101,263,'上边接口：USB-C / microSD / 电源',ha='center',fontsize=9)

ax2=fig.add_axes([.365,.17,.27,.64]);ax2.set_aspect('equal');ax2.set_xlim(-10,212);ax2.set_ylim(270,-10);ax2.axis('off')
rect(ax2,0,0,202,244,'#454442',r=7)
rect(ax2,13,21,176,202,'#ae8867',ec='#c1a383',r=5)
ax2.text(101,110,'木饰可见区\n176 × 202',ha='center',va='center',fontsize=13)
ax2.text(101,151,'平面复合嵌件\n四周塑料护边',ha='center',fontsize=11)
ax2.text(101,262,'后盖维修入口不被永久覆盖',ha='center',fontsize=9)
fig.text(.39,.84,'礼赠版背面',fontsize=14,weight='bold')

ax3=fig.add_axes([.68,.19,.28,.62]);ax3.set_xlim(0,1);ax3.set_ylim(0,1);ax3.axis('off')
ax3.text(0,1.02,'木饰分层／由外向内',fontsize=14,weight='bold')
layers=[('低光泽保护层','#cfc4af'),('天然木皮 · 约0.3–0.5mm试样','#a77a54'),('稳定背衬 · 工艺待选','#d4c6ae'),('适配胶层 · 型号待定','#c8c5be'),('塑料后盖凹位','#73716b'),('独立内部承载结构','#a6a8a6')]
for i,(label,col) in enumerate(layers):
    y=.85-i*.125
    rect(ax3,0,y,.98,.09,col,ec='#99968e',r=.015)
    ax3.text(.49,y+.045,label,ha='center',va='center',fontsize=11,color='white' if i==4 else INK)
ax3.text(0,.045,'木饰不承担屏幕定位、按键反力\n或电池固定；层厚须由样件闭合。',fontsize=11,color=MID)
fig.text(.045,.045,'主机约10.5mm厚为布局目标；示意未展示屏幕IC、排线、支承与电池，不得据图直接开模。',fontsize=11,color=MID)
save(fig,'02_layout_material')

P=[399,499,599]; S=[100,180,260]; C=150;F=100000;N=5000;r=.9
v=np.array([[p*r-s-C-F/N for s in S] for p in P])
fig=plt.figure(figsize=(11.4,6.8),facecolor=BG)
fig.text(.07,.93,'售价能否成立，先看合格屏成本与销量',fontsize=21,weight='bold')
fig.text(.07,.87,'以下是规划情景，非供应商报价；余额未扣完全部经营费用。',fontsize=12,color=MID)
ax=fig.add_axes([.15,.31,.71,.47]);ax.set_facecolor(BG)
ax.imshow(v,cmap='BrBG',vmin=-280,vmax=280,aspect='auto')
ax.set_xticks(range(3),[f'S = {s}元' for s in S]);ax.set_yticks(range(3),[f'成交 {p}元' for p in P]);ax.tick_params(length=0,pad=12,labelsize=12)
ax.xaxis.tick_top();ax.spines[:].set_visible(False)
for i in range(3):
    for j in range(3):
        ax.text(j,i,f'{v[i,j]:.2f} 元',ha='center',va='center',fontsize=18,weight='bold',color='white' if abs(v[i,j])>190 else INK)
for k in [.5,1.5]:ax.axhline(k,color=BG,lw=3);ax.axvline(k,color=BG,lw=3)
fig.text(.07,.205,'公式：A = 成交价 × 0.90 − 屏幕S − 非屏150 − 100000 / 5000',fontsize=12)
fig.text(.07,.145,'只售1000台：每格再减80元；非屏成本变为200元：每格再减50元。',fontsize=12)
fig.text(.07,.085,'木饰、前光、触屏另算；回款系数、成本、销量和一次性投入均须用实际数据替换。',fontsize=10.5,color=MID)
save(fig,'03_cost_sensitivity')

params={'status':'nominal concept; not tooling release or supplier quotation','date':'2026-11-13','currency':'CNY','market':'mainland China','body_mm':[202,244,10.5],'active_area_mm':[157.25,209.66],'wood_visible_mm':[176,202],'cost_model':{'screen_scenarios':[100,180,260],'price_scenarios':P,'other_variable_target':C,'fixed_cost_assumption':F,'sold_units_assumption':N,'net_receipt_factor_assumption':r,'wood_increment_target':[15,30],'balance_table':v.tolist()},'wood_raw_example':{'area_m2':.176*.202,'utilisation_assumption':.65,'yuan_per_m2_public_reference':[25,43],'cost_yuan':[.176*.202/.65*x for x in [25,43]]}}
params.update(version='2.1', revision_date='2026-12-06', touch_centers_mm=[[8,30],[194,30],[8,214],[194,214],[75,234],[101,234],[127,234]], ring_centerline_diameter_mm=4, ink_stroke_mm=0.5, reading_corner_action='next_page')
(ROOT/'design_parameters.json').write_text(json.dumps(params,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
assert sum([48,20,22,8,8,20,8,5,11])==C
assert abs(v[1,1]-99.1)<1e-8
print('Created two PNG/SVG figures and verified cost arithmetic.')
