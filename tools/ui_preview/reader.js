// 共用 24 × 24 线性图标。主机工具栏和墨水屏使用同一套路径。
const paths = {
  rikka:'M12 12V2L15 5M12 2L9 5 M12 12L20.66 7L19.56 11.1M20.66 7L16.56 5.9 M12 12L20.66 17L16.56 18.1M20.66 17L19.56 12.9 M12 12V22L9 19M12 22L15 19 M12 12L3.34 17L4.44 12.9M3.34 17L7.44 18.1 M12 12L3.34 7L7.44 5.9M3.34 7L4.44 11.1',
  home:'M3 10L12 2.7 21 10V20Q21 21 20 21H15V14H9V21H4Q3 21 3 20Z',
  shelf:'M3 4H7V20H3Z M10 4H13V20H10Z M15.5 5L19 4 23 19 19.5 20Z',
  read:'M12 6Q7 3 2 5V19Q7 17 12 20Q17 17 22 19V5Q17 3 12 6V20',
  toc:'M9 5H21M9 12H21M9 19H21M3 5H4M3 12H4M3 19H4',
  wifi:'M1.8 8Q12 -1 22.2 8M5.3 12Q12 6 18.7 12M8.6 16Q12 13 15.4 16M11.6 20H12.4',
  settings:'M9.8 2H14.2L15 4.6 17 5.8 19.8 5.2 22 9 20 11V13L22 15 19.8 18.8 17 18.2 15 19.4 14.2 22H9.8L9 19.4 7 18.2 4.2 18.8 2 15 4 13V11L2 9 4.2 5.2 7 5.8 9 4.6Z M15.5 12A3.5 3.5 0 1 1 8.5 12A3.5 3.5 0 1 1 15.5 12',
  about:'M22 12A10 10 0 1 1 2 12A10 10 0 1 1 22 12M12 11V17M12 7V7.4',
  image:'M4 3H20Q21 3 21 5V19Q21 21 19 21H5Q3 21 3 19V5Q3 3 4 3Z M3 17L8 12 12 16 17 10 21 14 M11 8A1.5 1.5 0 1 1 8 8A1.5 1.5 0 1 1 11 8',
  bookmark:'M6 3H18V21L12 17 6 21Z',
  arrow:'M9 5L16 12 9 19', back:'M20 12H4M11 5L4 12 11 19',
  folder:'M2 6Q2 4 4 4H9L12 7H20Q22 7 22 9V18Q22 20 20 20H4Q2 20 2 18Z',
  camera:'M3 7H7L9 4H15L17 7H21Q22 7 22 9V18Q22 20 20 20H4Q2 20 2 18V9Q2 7 3 7M16 13A4 4 0 1 1 8 13A4 4 0 1 1 16 13',
  expand:'M3 9V3H9M15 3H21V9M21 15V21H15M9 21H3V15',
  shrink:'M9 3V9H3M15 3V9H21M21 15H15V21M9 21V15H3',
  monitor:'M2 4H22V17H2Z M8 21H16M12 17V21',
  tap:'M4 3L21 11 13 13 10 21Z',
  swipe:'M12 2V22M7 7L12 2 17 7M7 17L12 22 17 17',
  down:'M12 3V21M5 14L12 21 19 14',
  right:'M3 12H21M14 5L21 12 14 19',
  sun:'M17 12A5 5 0 1 1 7 12A5 5 0 1 1 17 12M2 12H4M20 12H22M12 2V4M12 20V22M5 5L6.5 6.5M5 19L6.5 17.5M19 5L17.5 6.5M19 19L17.5 17.5'
}

const reader = (() => {
  const screen = document.querySelector('#screen')
  const ctx = screen.getContext('2d', {willReadFrequently:true})
  const sans = '"Noto Sans CJK SC","Microsoft YaHei",sans-serif'
  const serif = '"Noto Serif CJK SC","Songti SC",SimSun,serif'
  const latin = 'Arial,sans-serif'
  const ink='#000', gray='#555', light='#aaa', white='#fff'
  const tabs = [['home','首页'],['shelf','书架'],['wifi','传书'],['settings','设置']]
  const photos = [art.landscape,art.covers[1],art.covers[2],art.covers[3]]
  const faces = [serif,sans]
  const state = {
    view:'home', order:[0,1,2,3,4], page:[4,2,0,1,-1], photo:0,
    chapterStart:0, face:0, size:30, reverse:false, progress:true, rule:false,
    levels:4, fit:true
  }
  const targets=[]
  const current = () => state.order[0]
  const book = () => books[current()]
  const page = () => state.page[current()]
  const percent = id => Math.round(100*(state.page[id]+1)/books[id].sections.length)
  const title = id => books[id].title
  const chapterName = i => '第'+['一','二','三','四','五','六','七','八','九','十','十一','十二'][i]+'章'
  const currentChapter = () => chapterName(page())+'  '+book().sections[page()][0]

  function text(str,x,y,size,weight=400,color=ink,font=sans,align='left') {
    ctx.fillStyle=color
    ctx.font=weight+' '+size+'px '+font
    ctx.textAlign=align
    ctx.textBaseline='middle'
    ctx.fillText(str,x,y)
  }
  function box(x,y,w,h,color=ink,r=0) {
    ctx.fillStyle=color
    ctx.beginPath()
    ctx.roundRect(x,y,w,h,r)
    ctx.fill()
  }
  function icon(name,x,y,size,color=ink,stroke=1.8,solid=false) {
    ctx.save()
    ctx.translate(x-size/2,y-size/2)
    ctx.scale(size/24,size/24)
    ctx.lineWidth=stroke
    ctx.lineJoin=ctx.lineCap='round'
    ctx.strokeStyle=ctx.fillStyle=color
    const path=new Path2D(paths[name])
    if (solid) ctx.fill(path)
    ctx.stroke(path)
    ctx.restore()
  }
  function target(x,y,w,h,action) { targets.push({x,y,w,h,action}) }
  function hit(x,y) { return targets.find(t=>x>=t.x && x<t.x+t.w && y>=t.y && y<t.y+t.h) }
  function go(view) {
    state.view=view
    if (view==='toc') state.chapterStart=Math.floor(page()/8)*8
    draw()
  }
  function openBook(id) {
    state.order=[id,...state.order.filter(i=>i!==id)]
    state.page[id]=Math.max(0,state.page[id])
    go('read')
  }
  function back() {
    const parent={read:'shelf',toc:'read',image:'photos',photos:'shelf',about:'settings',
      display:'settings',typeset:'settings',picture:'settings'}
    go(parent[state.view] || 'home')
  }
  function turn(delta) {
    const limit=book().sections.length
    if (state.view==='read') state.page[current()]=Math.max(0,Math.min(page()+delta,limit-1))
    if (state.view==='toc') state.chapterStart=Math.max(0,Math.min(state.chapterStart+delta*8,Math.floor((limit-1)/8)*8))
    if (state.view==='image') state.photo=(state.photo+delta+photos.length)%photos.length
    draw()
  }
  function swipe(dx,dy,y) {
    const vertical=Math.abs(dy)>Math.abs(dx)
    if (!vertical && dx>0) return back()
    if (state.view==='read' && vertical && y<56) return go('toc')
    if (vertical || state.view==='read' || state.view==='image') turn(vertical && dy>0 ? -1 : 1)
  }

  function bottom() {
    box(0,699,480,2)
    tabs.forEach(([view,label],i)=>{
      const x=60+120*i, active=state.view===view
      const color=active?ink:gray
      if (active) box(x-32,699,64,6)
      icon(view,x,735,34,color,active?2.2:1.8)
      text(label,x,773,21,active?700:500,color,sans,'center')
      target(i*120,700,120,100,()=>go(view))
    })
  }
  function heading(label,sub='') {
    text(label,28,49,35,700)
    text(sub,452,53,21,500,gray,sans,'right')
    box(28,93,424,2)
  }
  function footer(hint='') {
    box(28,710,424,2)
    icon('back',45,755,28)
    text('返回',72,755,24,500)
    target(0,712,148,88,back)
    text(hint,452,755,20,400,gray,sans,'right')
  }
  function bookRow(id,y,h) {
    const cy=y+h/2
    const cover=art.covers[id]
    ctx.save()
    ctx.beginPath()
    ctx.roundRect(30,cy-37,56,74,3)
    ctx.clip()
    if (id===0) ctx.drawImage(cover,285,0,195,280,30,cy-37,56,74)
    else ctx.drawImage(cover,30,cy-37,56,74)
    ctx.restore()
    if(id===2 || id===0) {
      ctx.strokeStyle=gray
      ctx.lineWidth=1
      ctx.stroke()
    }
    text(title(id),108,cy-15,26,600)
    text(books[id].author+'   ·   '+books[id].format,108,cy+20,18,400,gray)
    const p=percent(id)
    text(p===0?'未读':p===100?'读完':p+'%',416,cy,21,500,gray,p>0 && p<100?latin:sans,'right')
    icon('arrow',444,cy,21,gray)
    target(0,y,480,h,()=>openBook(id))
  }

  function home() {
    icon('rikka',45,39,39,ink,2.1)
    text('Rikka Reader',75,41,29,700,ink,'Georgia,"Liberation Serif",serif')
    text('4.05 V',396,41,20,500,ink,latin,'right')
    box(408,30,39,21,ink,4)
    box(410,32,35,17,white,2)
    box(412,34,28,13,ink,1)
    box(448,36,4,9,ink,1)
    ctx.drawImage(art.landscape,0,72)
    icon('bookmark',40,109,23,ink,1.7,true)
    text('继续阅读',61,109,21,500)
    text(book().title,27,163,42,700,ink,serif)
    text(currentChapter(),30,210,21,500)
    const p=percent(current())
    box(30,245,114,5,light,2)
    box(30,245,Math.round(p*1.14),5)
    text(p+'%',157,248,20,600,ink,latin)
    target(0,72,480,286,()=>go('read'))

    text('最近阅读',28,396,26,700)
    text('全部书籍',423,397,20,500,gray,sans,'right')
    icon('arrow',443,397,22,gray)
    target(285,358,195,60,()=>go('shelf'))
    state.order.slice(1,4).forEach((id,i)=>{
      if (i) box(108,421+i*92,344,1,light)
      bookRow(id,421+i*92,92)
    })
    bottom()
  }
  function shelf() {
    heading('我的书架',books.length+' 本书')
    state.order.forEach((id,i)=>{
      if(i) box(108,96+i*102,344,1,light)
      bookRow(id,96+i*102,102)
    })
    box(28,606,424,1,light)
    row(606,'图片文件夹',photos.length+' 张',()=>go('photos'),'folder',92)
    bottom()
  }
  function row(y,label,value,action,symbol='',h=96) {
    const cy=y+h/2
    if (symbol) icon(symbol,47,cy,31)
    text(label,symbol?84:30,cy,25,500)
    text(value,413,cy,21,400,gray,sans,'right')
    icon('arrow',443,cy,22)
    target(0,y,480,h,action)
  }
  function contents() {
    const n=book().sections.length
    heading('目录',book().title)
    book().sections.slice(state.chapterStart,state.chapterStart+8).forEach(([name],i)=>{
      const k=i+state.chapterStart, y=101+i*76, active=page()===k
      text(chapterName(k),30,y+38,22,500,active?ink:gray)
      text(name,164,y+38,25,active?700:400)
      if (active) icon('bookmark',433,y+38,25,ink,1.5,true)
      if (i!==7) box(28,y+75,424,1,light)
      target(0,y,480,76,()=>{state.page[current()]=k;go('read')})
    })
    footer(n<=8?'共 '+n+' 章':'上下滑动    '+(state.chapterStart/8+1)+' / '+Math.ceil(n/8))
  }
  function read() {
    const [name,...paragraphs]=book().sections[page()]
    const font=faces[state.face], size=state.size
    text(book().title,28,37,20,500,gray)
    text(chapterName(page()),452,37,20,500,gray,sans,'right')
    text(name,28,109,37,700,ink,font)
    let y=188
    const chars=Math.floor(428/size)
    for (const paragraph of paragraphs) {
      let line='　　'+paragraph
      while (line) {
        let count=chars
        if ('，。、“”！？'.includes(line[count])) count--
        text(line.slice(0,count),Math.floor((480-chars*size)/2),y,size,400,ink,font)
        line=line.slice(count)
        y+=Math.round(size*1.5)
      }
      y+=14
    }
    if (state.progress) {
      if (state.rule) box(28,726,424,1,gray)
      text((page()+1)+' / '+book().sections.length,28,762,20,500,gray,latin)
      const p=percent(current())
      box(117,760,248,4,light)
      box(117,760,Math.round(p*2.48),4)
      text(p+'%',452,762,20,500,gray,latin,'right')
    }
    target(0,0,240,800,()=>turn(-1))
    target(240,0,240,800,()=>turn(1))
  }
  function photosPage() {
    heading('图片',photos.length+' 张')
    const names=['湖畔.jpg','灯塔.bmp','枝叶.jpg','行星.jpg']
    photos.forEach((photo,i)=>{
      const y=99+144*i
      const side=Math.min(photo.width,photo.height)
      ctx.drawImage(photo,(photo.width-side)/2,(photo.height-side)/2,side,side,29,y+24,96,96)
      text(names[i],152,y+72,24,500)
      icon('arrow',443,y+72,22)
      if(i) box(28,y,424,1,light)
      target(0,y,480,144,()=>{state.photo=i;go('image')})
    })
    footer()
  }
  function imagePage() {
    const photo=photos[state.photo]
    const scale=(state.fit?Math.min:Math.max)(480/photo.width,800/photo.height)
    const w=photo.width*scale,h=photo.height*scale
    ctx.drawImage(photo,(480-w)/2,(800-h)/2,w,h)
    target(0,0,120,64,back)
  }
  function settings() {
    const size=state.size+' px', face=state.face?'黑体':'宋体'
    const levels=state.levels+' 级灰度', mode=state.reverse?'黑底白字':'白底黑字'
    const choices={
      settings:['设置',[
        ['阅读排版',face+'  '+size,'typeset','read'],
        ['图片显示',levels,'picture','image'],
        ['屏幕显示',mode,'display','sun'],
        ['关于设备','','about','about']
      ]],
      typeset:['阅读排版',[
        ['正文字体',face,()=>state.face=1-state.face],
        ['正文字号',size,()=>state.size=state.size===32?26:state.size+2]
      ]],
      picture:['图片显示',[
        ['图片灰度',levels,()=>state.levels=state.levels===4?16:4],
        ['缩放方式',state.fit?'完整显示':'填满屏幕',()=>state.fit=!state.fit]
      ]],
      display:['屏幕显示',[
        ['显示模式',mode,()=>state.reverse=!state.reverse],
        ['阅读进度',state.progress?'显示':'隐藏',()=>state.progress=!state.progress],
        ['页脚分隔线',state.rule?'显示':'隐藏',()=>state.rule=!state.rule]
      ]]
    }
    const [label,items]=choices[state.view]
    heading(label)
    items.forEach(([key,value,action,symbol],i)=>{
      const y=96+i*100
      row(y,key,value,()=>{
        if (typeof action==='string') go(action)
        else {action();draw()}
      },symbol,100)
      box(28,y+99,424,1,light)
    })
    if(state.view==='settings') return bottom()
    if(state.view==='typeset') {
      text('排版预览',30,370,20,500,gray)
      text('清早推开窗，山谷里盛满了',30,439,state.size,400,ink,faces[state.face])
      text('雾。松树只露出树梢。',30,494,state.size,400,ink,faces[state.face])
    }
    if(state.view==='picture') {
      for(let i=0;i<state.levels;i++){
        const v=Math.round(i*255/(state.levels-1))
        box(32+i*416/state.levels,380,416/state.levels,74,'rgb('+v+','+v+','+v+')')
      }
      box(32,454,416,1,light)
    }
    footer('点击选项切换')
  }
  function wifi() {
    heading('Wi-Fi 传书','演示模式')
    icon('wifi',240,185,86)
    text('等待设备连接',240,264,29,600,ink,sans,'center')
    text('1    连接阅读器热点',30,364,22,500,gray)
    text('BKReader-7258',30,418,31,600,ink,latin)
    box(28,469,424,1,light)
    text('2    在浏览器中打开',30,524,22,500,gray)
    text('http://192.168.188.1',30,578,31,600,ink,latin)
    text('主机预览不会开启热点',240,657,20,400,gray,sans,'center')
    bottom()
  }
  function about() {
    heading('关于设备')
    icon('rikka',240,212,95)
    text('Rikka Reader',240,310,40,700,ink,'Georgia,serif','center')
    const specs=[['主控','BK7258'],['屏幕','480 × 800'],['电子书','TXT / EPUB'],['图片','JPEG / BMP']]
    specs.forEach(([k,v],i)=>{
      text(k,30,407+76*i,23,500)
      text(v,450,407+76*i,23,500,gray,latin,'right')
      box(28,445+76*i,424,1,light)
    })
    footer('主机预览版')
  }
  const views={home,shelf,read,toc:contents,photos:photosPage,image:imagePage,
    settings,display:settings,typeset:settings,picture:settings,wifi,about}
  function draw() {
    targets.length=0
    box(0,0,480,800,white)
    views[state.view]()
    // 直接量化最终屏幕像素，导出的 PNG 保持相同灰阶。
    const step=255/((['image','picture'].includes(state.view)?state.levels:4)-1)
    const frame=ctx.getImageData(0,0,480,800)
    const data=frame.data
    for (let i=0;i<data.length;i+=4) {
      const v=Math.round(data[i]/step)*step
      data[i]=data[i+1]=data[i+2]=state.reverse?255-v:v
    }
    ctx.putImageData(frame,0,0)
    screen.dispatchEvent(new Event('render'))
  }
  return {screen,state,go,back,swipe,hit,turn,draw}
})()
