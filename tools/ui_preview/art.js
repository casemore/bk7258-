// 离线生成封面和插图。固定种子使同一幅画在翻页后保持不变。
const art = (() => {
  function paper(w, h, seed, paint) {
    const canvas = document.createElement('canvas')
    canvas.width = w
    canvas.height = h
    const ctx = canvas.getContext('2d')
    function random() {
      seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0
      return seed / 4294967296
    }
    function line(points, color, width = 1) {
      ctx.strokeStyle = color
      ctx.lineWidth = width
      ctx.beginPath()
      for (const [x,y] of points) ctx.lineTo(x,y)
      ctx.stroke()
    }
    function fill(points, color) {
      ctx.fillStyle = color
      ctx.beginPath()
      for (const [x,y] of points) ctx.lineTo(x,y)
      ctx.fill()
    }
    function disc(x,y,r,color) {
      ctx.fillStyle = color
      ctx.beginPath()
      ctx.arc(x,y,r,0,Math.PI*2)
      ctx.fill()
    }
    ctx.fillStyle = '#fff'
    ctx.fillRect(0,0,w,h)
    paint({ctx,random,line,fill,disc})
    return canvas
  }

  function mountains({ctx,random,line,fill,disc}) {
    const ink = '#111'
    function pine(x,y,h,color) {
      line([[x,y],[x,y-h]], color, Math.max(1,h/53))
      for (let j=0;j<72;j++) {
        const t = random()*.84, r = h*(.015+.16*t)*(.4+random()*.7)*(j%2 ? -1 : 1)
        const b = y-h+t*h
        fill([[x,b],[x+r,b+h*.09],[x+r*.4,b+h*.07],[x+r*.73,b+h*.096],[x,b+h*.08]],color)
      }
    }
    // Midpoint displacement keeps each horizon continuous.
    function ridge(nodes,color,base,roughness,trees=0) {
      const edge = []
      function split(x,y,u,v) {
        if (u-x < 2) { edge.push([x,y]); return }
        const m = (x+u)/2, n = (y+v)/2+(random()-.5)*roughness*Math.pow(u-x,.72)
        split(x,y,m,n)
        split(m,n,u,v)
      }
      for(let i=1;i<nodes.length;i++) split(...nodes[i-1],...nodes[i])
      fill([...edge,[nodes.at(-1)[0],base],[nodes[0][0],base]],color)
      for (const [x,y] of edge) {
        if (trees && random()<.55) {
          const h=trees*(random()+.1)
          fill([[x-h*.16,y+4],[x,y-h],[x+h*.16,y+4]],color)
        }
        if (!trees && random()<.65) {
          const len = random()*(base-y)
          line([[x,y],[x-len*.7,y+len*.6],[x-len*.95,y+len]],'#ffffff80',random()*1.8)
        }
      }
    }
    disc(337,61,34,'#aaa')
    ridge([[212,200],[265,142],[277,149],[316,98],[343,129],[405,65],[480,142]],'#bbb',200,1.55)
    ridge([[204,207],[262,169],[289,175],[364,112],[395,130],[450,74],[480,96]],'#666',205,1.25)
    ridge([[0,200],[62,206],[105,213],[154,207],[227,214]],'#aaa',216,.88)
    ridge([[200,217],[258,201],[291,184],[336,190],[396,158],[480,121]],'#515151',217,.95,11)
    ridge([[280,222],[360,207],[385,184],[420,183],[480,148]],ink,223,.78,21)
    for(let i=0;i<400;i++) {
      const y=208+random()*78, x=random()*480
      line([[x,y],[x+random()*36,y]],random()<.55?'#fff':'#777',random()*1.45)
    }
    for (const [x,y,s] of [[236,67,8],[266,43,6],[281,58,5],[215,48,4],[248,31,3]]) {
      line([[x-s,y-s*.55],[x-s*.33,y-s*.38],[x,y],[x+s*.35,y-s*.52],[x+s,y-s*.78]],ink,1.6)
    }
    // A lone sail and its broken reflection.
    fill([[235,236],[267,236],[261,241],[242,241]],ink)
    fill([[250,212],[250,234],[239,234]],ink)
    fill([[252,219],[252,234],[260,234]],ink)
    for(let i=0;i<8;i++) line([[242+random()*10,244+i*2],[252+random()*10,244+i*2]],'#777')
    ridge([[0,218],[48,223],[100,228],[161,252],[194,258]],'#555',260,.6,13)
    ridge([[0,232],[42,249],[121,268],[210,282],[300,289],[410,255],[480,238]],ink,290,.75,9)
    for(const [x,y,h] of [[4,256,66],[23,251,44],[57,269,52],[79,265,34],[116,281,27],
      [363,281,51],[383,275,32],[403,280,88],[435,267,122],[459,260,97],[477,264,173]]) pine(x,y,h,ink)
  }

  function stars({ctx,random,disc,line,fill}, moon) {
    ctx.fillStyle='#111'
    ctx.fillRect(0,0,240,320)
    for(let i=0;i<220;i++) disc(random()*240,random()*320,random()*1.7,'#fff')
    if (moon) {
      disc(116,143,70,'white')
      disc(139,130,57,'#111')
      for(let i=0;i<6;i++) {
        const y=240+i*19
        line([[0,y-17],[72,y+8],[134,y-12],[200,y+9],[240,y-4]],'white',3)
      }
    } else {
      ctx.translate(120,165)
      ctx.rotate(-.47)
      disc(0,0,76,'white')
      for(let i=-70;i<=70;i+=7) {
        const d=Math.sqrt(76**2-i**2)
        line([[-d,i],[d,i]],'#111',i/26+3)
      }
      for (let r=104;r<169;r+=9) {
        ctx.beginPath()
        ctx.ellipse(0,0,r,r/5,0,-.84,Math.PI+.84)
        ctx.strokeStyle='#fff'
        ctx.lineWidth=4
        ctx.stroke()
      }
      fill([[-4,-120],[0,-138],[4,-120],[22,-116],[4,-112],[0,-94],[-4,-112],[-22,-116]],'white')
    }
  }
  function sea({ctx,random,disc,line,fill}) {
    ctx.fillStyle='#111'
    ctx.fillRect(0,0,240,320)
    disc(128,108,77,'white')
    for(let j=0;j<23;j++) {
      const x=random()*240, y=random()*220
      line([[x-50,y],[x,y]],'#999',2)
    }
    fill([[85,245],[105,97],[143,97],[162,247]],'white')
    fill([[124,100],[143,97],[164,243],[127,241]],'#555')
    fill([[98,98],[98,88],[104,88],[104,64],[95,64],[124,41],[153,64],[144,64],[144,88],[150,88],[150,98]],'#111')
    fill([[112,68],[136,68],[136,86],[112,86]],'white')
    for(let i=0;i<3;i++) ctx.fillRect(111,114+i*37,7,15)
    for(let y=200;y<330;y+=9) {
      const a=Array.from({length:61},(_,i)=>[i*4,y+Math.sin(i*.19+y/21)*12+random()*6])
      fill([...a,[240,340],[0,340]],'#111')
      line(a,'white',3)
    }
  }
  function leaves({ctx,random,line}) {
    for (let j=0;j<3;j++) {
      ctx.save()
      ctx.translate(j*70+20,350)
      ctx.rotate([.1,.5,-.3][j])
      const h=[244,320,350][j]
      line([[0,0],[0,-h]],'#111',4)
      for(let i=1;i<8;i++) {
        const y=-i*h/8, r=(i%2 ? -1 : 1)*(40+random()*35)
        ctx.beginPath()
        ctx.moveTo(0,y)
        ctx.quadraticCurveTo(r*.1,y-52,r,y-65)
        ctx.quadraticCurveTo(r*.85,y-4,0,y)
        ctx.fillStyle=j===1?'#666':'#111'
        ctx.fill()
        line([[0,y],[r*.78,y-51]],'white',2)
      }
      ctx.restore()
    }
  }
  const landscape=paper(480,286,41,mountains)
  const covers=[landscape,paper(240,320,7,sea),paper(240,320,8,leaves),
    paper(240,320,12,p=>stars(p,false)),paper(240,320,14,p=>stars(p,true))]
  return {landscape,covers}
})()
