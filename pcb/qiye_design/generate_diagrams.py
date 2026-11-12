"""QIYE nominal geometry diagrams. Concept inputs, NOT production CAD.
Run: python generate_diagrams.py (requires matplotlib and numpy).
"""
from pathlib import Path
import json
import math
import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib import font_manager
from matplotlib.patches import Rectangle, FancyBboxPatch, Circle, Arc

ROOT = Path(__file__).resolve().parent
OUT = ROOT / 'assets'
OUT.mkdir(exist_ok=True)
font_file = Path('C:/Windows/Fonts/msyh.ttc')
if font_file.exists():
    font_manager.fontManager.addfont(str(font_file))
    plt.rcParams['font.family'] = font_manager.FontProperties(fname=str(font_file)).get_name()
else:
    plt.rcParams['font.family'] = ['Microsoft YaHei', 'Noto Sans CJK SC', 'SimHei', 'sans-serif']
plt.rcParams.update({'axes.unicode_minus': False, 'svg.fonttype': 'path', 'font.size': 10})
BG='#f6f4ef'; INK='#24302f'; MID='#768580'; ACC='#476a62'; MAT='#e7e4dc'; PAPER='#fffef9'
plt.rcParams['text.color']=INK

P = {'status':'nominal concept only; not tooling release', 'units':'mm',
     'portrait_body':{'width':202,'height':238,'thickness_target':9.6,'local_max_target':10.8,'corner_radius':6},
     'active_area':{'x':22.375,'y':14.17,'width':157.25,'height':209.66},
     'page_controls':{'P1':[8,30],'P2':[194,30],'P3':[8,208],'P4':[194,208]},
     'page_pad_envelope':[8,28], 'utility_controls':{'B':[83,231],'M':[119,231]},
     'top_edge_interfaces':{'usb_c_x':101,'charge_light_x':109,'microSD_x':130,'power_x':146},
     'rotation':'CCW 90 degrees: x_new=y, y_new=202-x',
     'stand':{'pivot_distance_from_bottom':130,'effective_leg_length':130,'angles_deg':[50,60,70]},
     'mass_budget_g':{'display':67,'battery':61,'boards':45,'chassis':50,'shells':58,'inputs':18,'assembly':21,'reserve':20},
     'accessory_mass_budget_g':[140,180]}
P['mass_budget_total_g']=sum(P['mass_budget_g'].values())
P['stand']['support_depth_mm']={str(a):round(260*math.cos(math.radians(a)),3) for a in [50,60,70]}
(ROOT/'design_parameters.json').write_text(json.dumps(P,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')

def save(fig,name):
    fig.savefig(OUT/(name+'.png'),dpi=170,facecolor=BG,bbox_inches='tight')
    fig.savefig(OUT/(name+'.svg'),facecolor=BG,bbox_inches='tight')
    plt.close(fig)

def rect(ax,x,y,w,h,fc=MAT,ec=INK,r=0,lw=1.2):
    if r:
        o=FancyBboxPatch((x,y),w,h,boxstyle=f'round,pad=0,rounding_size={r}',facecolor=fc,edgecolor=ec,linewidth=lw)
    else:o=Rectangle((x,y),w,h,facecolor=fc,edgecolor=ec,linewidth=lw)
    ax.add_patch(o);return o

def dim(ax,a,b,label,offset=0):
    ax.annotate('',xy=b,xytext=a,arrowprops={'arrowstyle':'<->','color':ACC,'lw':1})
    ax.text((a[0]+b[0])/2,(a[1]+b[1])/2+offset,label,ha='center',va='bottom',fontsize=10,color=ACC)

fig=plt.figure(figsize=(13.8,7.7),facecolor=BG)
fig.suptitle('QIYE 10.3｜名义布局与方向映射',x=.055,y=.98,ha='left',fontsize=20,weight='bold')
fig.text(.055,.925,'单位 mm · 非加工图 · 玻璃相对 AA 的偏置待供应商确认',fontsize=11,color=MID)
ax=fig.add_axes([.06,.13,.37,.74]);ax.set_aspect('equal');ax.set_xlim(-22,230);ax.set_ylim(257,-35);ax.axis('off')
rect(ax,0,0,202,238,r=6)
aa=P['active_area'];rect(ax,aa['x'],aa['y'],aa['width'],aa['height'],fc=PAPER,ec=MID,lw=.9)
ax.text(101,115,'有效显示区 AA\n157.25 × 209.66',ha='center',va='center',fontsize=14)
ax.text(101,145,'不以 AA 代替玻璃外形',ha='center',fontsize=10,color=MID)
for name,(x,y) in P['page_controls'].items():
    rect(ax,x-4,y-14,8,28,fc=ACC,ec=ACC,r=2)
    ax.text(x+10 if x<100 else x-10,y,name,ha='left' if x<100 else 'right',va='center',fontsize=9)
for name,(x,y) in P['utility_controls'].items():
    w=12 if name=='B' else 18
    rect(ax,x-w/2,y-3,w,6,fc='#aeb7b2',ec=MID,r=2,lw=.7)
    ax.text(x,y+12,name,ha='center',fontsize=9)
dim(ax,(0,-13),(202,-13),'202',-2)
ax.annotate('',xy=(-13,0),xytext=(-13,238),arrowprops={'arrowstyle':'<->','color':ACC})
ax.text(-18,119,'238',rotation=90,ha='center',va='center',color=ACC)
ax.text(101,-29,'标准竖屏',ha='center',fontsize=11)
ax.text(101,258,'P：默认下一页    B：返回／上一页    M：阅读／菜单',ha='center',fontsize=8.5)
ax2=fig.add_axes([.51,.36,.43,.50]);ax2.set_aspect('equal');ax2.set_xlim(-10,253);ax2.set_ylim(217,-17);ax2.axis('off')
rect(ax2,0,0,238,202,r=6)
rect(ax2,14.17,22.375,209.66,157.25,fc=PAPER,ec=MID,lw=.9)
ax2.text(119,93,'逆时针旋转 90°\n238 × 202',ha='center',va='center',fontsize=14)
for name,(x,y) in P['page_controls'].items():
    xx,yy=y,202-x
    rect(ax2,xx-14,yy-4,28,8,fc=ACC,ec=ACC,r=2)
    ax2.text(xx,yy+15 if yy<100 else yy-10,name,ha='center',fontsize=9)
for name,(x,y) in P['utility_controls'].items():
    xx,yy=y,202-x;w=12 if name=='B' else 18
    rect(ax2,xx-3,yy-w/2,6,w,fc='#aeb7b2',ec=MID,r=2,lw=.7)
    ax2.text(xx-12,yy,name,ha='center',va='center',fontsize=9)
ax2.text(119,218,'下方 P1／P3：左右手均可下一页',ha='center',fontsize=10,color=ACC)
ax3=fig.add_axes([.51,.11,.43,.17]);ax3.set_xlim(0,202);ax3.set_ylim(45,-20);ax3.axis('off')
rect(ax3,0,0,202,9.6,fc=MAT,ec=MID,r=3)
for name,x,w in [('USB-C',101,10),('充电灯',109,1),('microSD',130,12),('电源',146,14)]:
    rect(ax3,x-w/2,3,w,3.5,fc=ACC,ec=ACC,r=1,lw=.6)
    label_x={'USB-C':85,'充电灯':111,'microSD':139,'电源':169}[name]
    ax3.plot([x,label_x],[10,18],color=MID,lw=.7)
    ax3.text(label_x,21,name,ha='center',fontsize=9)
    ax3.text(label_x,34,f'x={x}',ha='center',fontsize=8,color=MID)
ax3.text(0,-10,'竖屏上短边｜开口按真实器件复核',fontsize=11)
save(fig,'02_layout')

fig,axs=plt.subplots(1,3,figsize=(13.8,6.6),facecolor=BG)
fig.subplots_adjust(left=.04,right=.98,top=.78,bottom=.19,wspace=.12)
fig.text(.05,.93,'支架几何｜倾角越大，后方支撑裕量越小',fontsize=20,weight='bold')
fig.text(.05,.865,'简化竖屏模型：H = 238，s = L = 130 mm；前脚在原点。忽略厚度、脚垫与转座偏置。',fontsize=11,color=MID)
for ax,ang in zip(axs,[50,60,70]):
    th=math.radians(ang);s=L=130;H=238
    xh=s*math.cos(th);zh=s*math.sin(th);D=xh+math.sqrt(L*L-zh*zh)
    xt=H*math.cos(th);zt=H*math.sin(th)
    ax.set_facecolor(BG);ax.set_aspect('equal');ax.set_xlim(-20,210);ax.set_ylim(-40,260);ax.axis('off')
    ax.plot([-15,205],[0,0],color=MID,lw=1.2)
    ax.plot([0,xt],[0,zt],color='#989f98',lw=10,solid_capstyle='round')
    ax.plot([xh,D],[zh,0],color=ACC,lw=7,solid_capstyle='round')
    ax.add_patch(Circle((xh,zh),5,fc=PAPER,ec=ACC,lw=2))
    ax.add_patch(Arc((0,0),60,60,theta1=0,theta2=ang,ec=ACC))
    ax.text(35,14,f'{ang}°',fontsize=12,color=ACC)
    cg=(119*math.cos(th),119*math.sin(th))
    ax.plot([cg[0],cg[0]],[0,cg[1]],ls='--',color=MID,lw=1)
    ax.scatter([cg[0]],[cg[1]],s=40,color=INK,zorder=5)
    ax.annotate('示意质心',xy=cg,xytext=(cg[0]-25,cg[1]+35),fontsize=9,arrowprops={'arrowstyle':'-','color':MID})
    dim(ax,(0,-18),(D,-18),f'D ≈ {D:.0f}',-17)
    ax.text(xh+12,zh+4,'铰点',fontsize=9)
    ax.set_title(f'{ang}°  '+{50:'阅读低档',60:'默认阅读',70:'照片陈列'}[ang],fontsize=13,pad=5)
fig.text(.05,.09,'稳定性须另验：恢复力矩 Wd 与推倒力矩 Fh 比较；高位按压、横屏、线缆拖拽和桌面摩擦均不可由此图判定通过。',fontsize=10,color=INK)
fig.text(.05,.045,'CAD 需闭合：支脚收纳、转座 0°/90°锁止、后组件承力路径、脚垫与接口避让。',fontsize=10,color=MID)
save(fig,'03_stand')

fig,axs=plt.subplots(1,4,figsize=(15.2,7.8),facecolor=BG)
fig.subplots_adjust(left=.035,right=.98,top=.82,bottom=.19,wspace=.20)
fig.text(.045,.94,'界面线框｜一个主入口，完整离线操作',fontsize=21,weight='bold')
fig.text(.045,.88,'非触屏 V1：P 区移动／翻页，B 返回，M 确认。照片与阅读不相互抢占显示。',fontsize=11,color=MID)
for ax,title in zip(axs,['01 相框','02 阅读','03 阅读菜单','04 书架']):
    ax.set_xlim(0,100);ax.set_ylim(145,0);ax.axis('off')
    rect(ax,1,1,98,140,fc=PAPER,ec=MID,r=3,lw=1)
    ax.set_title(title,fontsize=14,pad=15)
ax=axs[0]
rect(ax,8,16,84,100,fc='#e6e6df',ec='none')
xx=np.linspace(8,92,300)
for base,amp,fc in [(65,14,'#c2c6bd'),(85,17,'#8a958b'),(109,20,'#43574b')]:
    yy=np.clip(base-amp*(np.sin(xx*.05)+.35*np.cos(xx*.17)),16,116)
    ax.fill_between(xx,yy,116,color=fc)
ax.text(50,129,'照片态默认不常驻图标',ha='center',fontsize=9,color=MID)
ax=axs[1]
ax.text(12,15,'山间的一页',fontsize=13)
lines=['清晨的光落在书页上，','窗外的树影缓慢移动。','把手放在边框的下角，','轻轻翻过这一页。','','读到哪里，就停在哪里。','下一次坐下来，按一下','阅读键，故事接着展开。','','这是排版示意，不代表','最终字体或显示效果。']
for i,line in enumerate(lines):ax.text(12,29+i*7.7,line,fontsize=8.6)
ax.text(50,132,'18 / 240',ha='center',fontsize=8,color=MID)
ax=axs[2]
ax.text(12,16,'阅读菜单',fontsize=13)
items=['继续阅读','字号与排版','目录','书架','相框','设置']
for i,item in enumerate(items):
    y=33+i*14
    if i==1:rect(ax,8,y-8,84,12,fc=INK,ec=INK)
    ax.text(14,y,item,fontsize=11,color=PAPER if i==1 else INK)
ax.text(50,128,'上／下选择 · M 确认',ha='center',fontsize=8.5,color=MID)
ax=axs[3]
ax.text(12,16,'我的书架',fontsize=13)
for i,(title,status) in enumerate([('山间的一页','最近阅读 · 18 / 240'),('旅行随笔','EPUB · 未读'),('短篇集','TXT · 读至 32%'),('画与生活','EPB · 未读')]):
    y=35+i*23
    if i==0:rect(ax,8,y-12,84,21,fc='#e1e7e1',ec='none')
    ax.text(13,y-2,title,fontsize=10)
    ax.text(13,y+5,status,fontsize=7.5,color=MID)
ax.text(50,132,'SD 本地内容 · 无网可读',ha='center',fontsize=8,color=MID)
footers=['M：回到最近阅读\nP：下一张  B：上一张','P：下一页  B：上一页\nM：打开阅读菜单','上方 P：向上  下方 P：向下\nB：返回  M：确认','焦点清楚，不依赖滑动手势\n设备端可选已有内容']
for ax,t in zip(axs,footers):ax.text(50,152,t,ha='center',va='top',fontsize=9,linespacing=1.7)
fig.text(.045,.035,'模式原则：阅读期间不自动回相框；切换时取消未来轮播，已启动的驱屏序列在安全点结束。',fontsize=10,color=ACC)
save(fig,'04_ui')

fig,axs=plt.subplots(1,2,figsize=(13.8,7.0),facecolor=BG,gridspec_kw={'width_ratios':[1.1,1]})
fig.subplots_adjust(left=.05,right=.97,top=.80,bottom=.12,wspace=.18)
fig.text(.05,.94,'结构分工｜屏幕不承担按键与支架载荷',fontsize=21,weight='bold')
fig.text(.05,.87,'功能分层示意，非实际厚度与装配剖面；真实胶区、禁压区与电池空间须依据签样图。',fontsize=11,color=MID)
ax=axs[0];ax.set_xlim(0,110);ax.set_ylim(125,0);ax.axis('off')
ax.set_title('从前到后的功能层序（非力流）',fontsize=11,pad=12)
layers=[('前框＋独立键件',MAT),('屏模组／FPC 禁压区域','#cbd5cd'),('柔性固定／隔离',PAPER),('刚性承载框',ACC),('主板与电池平面分区','#d0d5d1'),('可维修后盖',MAT),('可拆后支架组件','#a5b3aa')]
for i,(name,color) in enumerate(layers):
    y=5+i*16
    rect(ax,3,y,95,11,fc=color,ec=MID,r=2,lw=.7)
    ax.text(50.5,y+5.5,name,ha='center',va='center',fontsize=10,color=PAPER if color==ACC else INK)
    if i<6:ax.annotate('',xy=(50.5,y+16),xytext=(50.5,y+11),arrowprops={'arrowstyle':'->','color':MID,'lw':1})
ax.text(50,123,'前保护盖闭合时：边框承力，屏面留隙',ha='center',fontsize=10,color=ACC)
ax=axs[1];ax.set_xlim(0,100);ax.set_ylim(125,0);ax.axis('off')
for x,y,w,h,txt,col in [(4,4,40,20,'按键输入力',MAT),(54,4,40,20,'支架／连接载荷',MAT),(16,48,68,24,'结构桥 → 承载框 → 周边',ACC),(16,95,68,21,'屏幕与电池独立保护',PAPER)]:
    rect(ax,x,y,w,h,fc=col,ec=MID,r=2)
    ax.text(x+w/2,y+h/2,txt,ha='center',va='center',fontsize=10,color=PAPER if col==ACC else INK)
for xx in [24,74]:ax.annotate('',xy=(50,48),xytext=(xx,24),arrowprops={'arrowstyle':'->','color':ACC,'lw':2})
ax.text(50,84,'不得通过玻璃传递这些载荷',ha='center',fontsize=11,color='#975f4b')
save(fig,'05_structure')
print('Generated 4 technical figure pairs and design_parameters.json')
