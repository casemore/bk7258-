// 主机侧只负责缩放、输入和截图，触摸坐标统一转换回 480 × 800。
const {screen:panel,state}=reader
const find = selector=>document.querySelector(selector)
const svg = name=>'<svg aria-hidden="true" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="'+paths[name]+'"/></svg>'
document.querySelectorAll('[data-icon]').forEach(el=>el.innerHTML=svg(el.dataset.icon))
const scenes = {home:'首页',shelf:'书架',read:'阅读',toc:'目录',image:'图片',wifi:'传书',settings:'设置',about:'关于'}
const shortcuts = Object.keys(scenes)
for (const [id,label] of Object.entries(scenes)) {
  const b=document.createElement('button')
  b.innerHTML=svg(id)+label
  b.title=label+' ('+(shortcuts.indexOf(id)+1)+')'
  b.onclick=e=>{
    reader.go(id)
    if(e.detail) b.blur()
  }
  find('nav').append(b)
}
const backTip=['right','向右拖动返回','Esc']
const turnTip=['swipe','上下拖动翻页','↑ ↓']
const hints={
  home:[['tap','点击上方插画继续阅读','Enter'],['shelf','点击书名打开最近阅读'],['monitor','按数字键切换界面','1 – 8']],
  shelf:[['tap','点击书名开始阅读'],['folder','点击文件夹浏览图片'],backTip],
  read:[['tap','点击左右半屏翻页','← →'],['down','从顶部下拉打开目录','M'],backTip],
  toc:[['tap','点击章节跳转'],turnTip,backTip],
  image:[['swipe','上下拖动切换图片','↑ ↓'],['tap','点击左上角返回相册'],backTip],
  wifi:[['wifi','热点与地址为演示数据'],['tap','点击底部导航离开传书'],backTip],
  settings:[['tap','点击分类查看选项'],['sun','点击选项切换设置'],backTip],
  about:[['tap','点击左下角返回设置'],backTip],
  photos:[['tap','点击图片全屏查看'],backTip]
}
panel.addEventListener('render',()=>{
  const id=state.view
  const scene=id==='photos'?'image':scenes[id]?id:'settings'
  panel.setAttribute('aria-label',scenes[scene]+'，阅读器触摸屏')
  Array.from(find('nav').children).forEach((b,i)=>b.setAttribute('aria-current',shortcuts[i]===scene))
  find('#hints').innerHTML=(hints[id] || hints[scene]).map(([icon,label,key])=>
    '<div class="tip">'+svg(icon)+label+(key?'<kbd>'+key+'</kbd>':'')+'</div>').join('')
})

let actual=false
function resize() {
  const focus=document.body.classList.contains('focus')
  const narrow=innerWidth<=820
  const height=innerHeight-(focus?20:narrow?104:134)
  const availableWidth=innerWidth-(focus || narrow?24:370)
  const scale=actual && !focus?1:Math.min(availableWidth/536,Math.max(420,height)/884,1.25)
  // 原尺寸超过窄窗口时从左边开始滚动，避免设备左侧被裁掉。
  find('main').style.minWidth=actual && !focus?(narrow?536:536+268+40+Math.ceil(innerWidth*.07))+'px':''
  find('#stage').style.width=536*scale+'px'
  find('#stage').style.height=884*scale+'px'
  find('#device').style.transform='scale('+scale+')'
  find('#auto').setAttribute('aria-pressed',!actual)
  find('#actual').setAttribute('aria-pressed',actual)
}
function toggleFocus() {
  const focus=document.body.classList.toggle('focus')
  find('#focus').innerHTML=svg(focus?'shrink':'expand')
  resize()
}
find('#focus').onclick=toggleFocus
find('#actual').onclick=()=>{actual=true; resize()}
find('#auto').onclick=()=>{actual=false; resize()}
find('#save').onclick=()=>{
  const link=document.createElement('a')
  link.download='Rikka-'+state.view+'-480x800.png'
  link.href=panel.toDataURL()
  link.click()
}
window.addEventListener('resize',resize)
function position(e) {
  const r=panel.getBoundingClientRect()
  return [(e.clientX-r.left)*480/r.width,(e.clientY-r.top)*800/r.height]
}
let start=null
panel.onpointerdown=e=>{
  if (!e.isPrimary || e.button!==0) return
  panel.setPointerCapture(e.pointerId)
  start={point:position(e),time:e.timeStamp}
}
panel.onlostpointercapture=()=>{start=null}
panel.onpointermove=e=>{
  if(!start) panel.style.cursor=reader.hit(...position(e))?'pointer':'default'
}
panel.onpointerup=e=>{
  if (!start || !e.isPrimary) return
  const [x,y]=position(e), [x0,y0]=start.point
  const dx=x-x0,dy=y-y0, distance=Math.hypot(dx,dy)
  const elapsed=e.timeStamp-start.time
  start=null
  if(Math.max(Math.abs(dx),Math.abs(dy))>=60) reader.swipe(dx,dy,y0)
  else if(distance<=24) {
    if(elapsed>=700 && state.view!=='read') reader.back()
    else reader.hit(x0,y0)?.action()
  }
}
window.addEventListener('keydown',e=>{
  if(e.ctrlKey || e.altKey || e.metaKey) return
  const key=e.key.toLowerCase()
  if(key==='enter' && e.target instanceof HTMLButtonElement && e.target.matches(':focus-visible')) return
  if (/^[1-8]$/.test(key)) reader.go(shortcuts[Number(key)-1])
  else if(key==='f' || (key==='escape' && document.body.classList.contains('focus'))) toggleFocus()
  else if(key==='escape' || key==='backspace') reader.back()
  else if(key==='m' && ['read','toc'].includes(state.view)) reader.go(state.view==='read'?'toc':'read')
  else if(key==='arrowleft' || key==='arrowup') reader.turn(-1)
  else if(key==='arrowright' || key==='arrowdown') reader.turn(1)
  else if(key==='enter' && state.view==='home') reader.go('read')
  else return
  e.preventDefault()
})
resize()
reader.draw()
document.fonts.ready.then(reader.draw)
