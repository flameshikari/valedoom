/* global notes, profile, remote, writes */
import {chromium} from '../rom-fixture.mjs'
import {readFileSync} from 'node:fs'
import assert from 'node:assert/strict'
const b=await chromium.launch({executablePath:process.env.CHROMIUM_PATH,ignoreDefaultArgs:['--hide-scrollbars']})
try{
const p=await b.newPage({viewport:{width:720,height:760},reducedMotion:'reduce'})
const errors=[]
p.on('pageerror',err=>errors.push(err.message))
p.setDefaultTimeout(5000)
await p.addInitScript(()=>Object.defineProperty(navigator,'requestMIDIAccess',{value:()=>{throw Error("unexpected MIDI")}}))
await p.route('**/preview.js',async route=>{
  const response=await route.fetch()
  await route.fulfill({response,body:await response.text()+'\nwindow.profile = () => Array.from(new Uint32Array(game.memory.buffer, game.preview_profile(), 18));'})
})
await p.route('**/vendor/webmidi.js',r=>r.fulfill({contentType:'text/javascript',body:`
import {buildSysex,parseSysex,CLASS_CMD} from './gp5flash.js'
function crc32(bytes) {
  let crc=0xffffffff
  for(const byte of bytes){
    crc^=byte
    for(let i=0;i<8;i++)crc=(crc>>>1)^((crc&1)?0xedb88320:0)
  }
  return ~crc>>>0
}
import {packNotes, defaultNotes} from '../pedal/backup.js'
import {planSave,STORE,STORE_SIZE} from './gp5store.js'
const store = new Uint8Array(STORE_SIZE).fill(255)
const record = planSave(store, 0x56445331, new Uint8Array(60).fill(1))
store.set(record.bytes, record.at)
const saved = planSave(store, 0x56444631, new Uint8Array([3,0,0,0]))
store.set(saved.bytes, saved.at)
export async function webMidiPorts(){
return {disconnect:async()=>window.disconnected=true,names:async()=>{await window.readDelay;return window.unplugged?[]:['OpenGP5']},open:async()=>({
 flush(){},close(){},recv(){return this.reply},
 send(raw){
 const [prefix,op,a,b]=parseSysex(raw).payload
 if(window.unplugged) throw Error('Disconnected')
 if(op===17 && window.fault==='read'){window.unplugged=true;this.reply=null;return}
 const bytes=new TextEncoder().encode(JSON.stringify({id:'valedoom',version:window.live?(window.overrideVersion || document.getElementById('engineVersion').textContent):'1.3.3',name:'VALEDOOM'}))
 const meta=new Uint8Array(16+((bytes.length+4)&~3))
 meta.set(new TextEncoder().encode("GP5META1"));meta[8]=meta.length-16;meta.set(bytes,12)
 new DataView(meta.buffer).setUint32(meta.length-4,crc32(bytes),true)
 if(op===5) {
   const payload=Uint8Array.from(parseSysex(raw).payload)
   const offset=new DataView(payload.buffer).getUint32(2,true)-STORE
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,1,...store.slice(offset,offset+payload[6])])
   return
 }
 if(window.live && op===17 && a===128 && parseSysex(raw).payload[4]===1){
   window.ping=true
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,1,49,83])
   return
 }
 if(window.live && op===17 && a===224) {
   window.notes ??= [40,44,46,45,50,49,51,48]
   const bytes=window.v4?new Uint8Array(new Uint32Array(packNotes([...notes,55,60])).buffer):notes
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,4,...bytes])
   return
 }
 if(window.live && op===16 && a===240){
   window.writes++
   window.remote.fill(0)
   window.remote[15]=1
   window.notes=defaultNotes.slice(0,8)
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,1])
   return
 }
 if(window.live && op===16 && a>=224){
   if(a===226)this.first=Array.from(parseSysex(raw).payload.slice(4))
   if(a===227)window.notes=[...this.first,...parseSysex(raw).payload.slice(4)]
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,1])
   return
 }
 if(window.live && op===17) {
   const bytes=new Uint8Array(80), view=new DataView(bytes.buffer)
   view.setUint32(0,0x56445331,true)
   window.remote.forEach((v,i)=>view.setUint32(i===15?74:4+4*i,v,true))
   bytes.set([1,0,12,0,9,0,12,0,1,0],64)
   bytes[78]=window.v4?4:2
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,40,...bytes])
   return
 }
 if(window.live && op===16) {
   const id=a&15, v=new DataView(Uint8Array.from(parseSysex(raw).payload.slice(4)).buffer).getUint32(0,true)
   let ok=1
   if(a===207) this.expect=v
   else {
     ok=+(a===223 && this.expect===window.remote[id])
     if(ok) window.remote[id]=v
     window.writes++
   }
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,ok])
   return
 }
 if(op===17 && window.legacy) {
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,0])
   return
 }
 if(op===17) {
   const bytes=new Uint8Array(74), view=new DataView(bytes.buffer)
   view.setUint32(0,0x56445331,true)
   view.setUint32(4,window.plucks ?? 70000,true)
   bytes.set([1,0,12,0,9,0,12,0,1,0],64)
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,37,...bytes])
   return
 }
 if(op===16){
   window.commands=(window.commands||0)+1
   const payload=parseSysex(raw).payload
   if(a===129) window.plucks=new DataView(Uint8Array.from(payload.slice(4)).buffer).getUint32(0,true)
   this.reply=buildSysex(CLASS_CMD,0,[prefix,op,1])
   return
 }
 const data=op===13?[1,1,1,...new TextEncoder().encode(window.other?'other':'valedoom'),0]:[meta.length,0,...meta.subarray(a,a+48)]
 this.reply=buildSysex(CLASS_CMD,0,[prefix,op,1,...data])
 }
})}}
`}))
await p.goto(process.argv[2])
await p.waitForSelector('html.ready')
assert(await p.locator('#openStats').isDisabled())
await p.locator('#connect').click()
await p.waitForSelector('#openStats:enabled')
assert.equal(await p.locator('#deviceState').textContent(),'OPENGP5 1.1.1 – VALEDOOM 1.3.3')
assert.equal(await p.locator('#connect span').textContent(),'Disconnect')
assert(await p.locator('#screen[data-connected]').count())
assert.equal(await p.locator('#standby').evaluate(el => getComputedStyle(el, '::after').content), 'none')
await p.locator('#connect').click()
await p.waitForSelector('#connect:enabled')
assert(await p.evaluate(()=>window.disconnected))
assert.equal(await p.locator('#screen[data-connected]').count(),0)
assert(await p.locator('#openStats').isDisabled())
assert.equal(await p.locator('#deviceState').textContent(),'Disconnected')
await p.locator('#connect').click()
await p.waitForSelector('#openStats:enabled')
await p.locator('#openStats').click()
await p.waitForSelector('#statsExport:enabled')
assert.equal(await p.locator('#statsTable tbody tr').count(),15)
assert.equal(await p.locator('#statsDialog header #statsReset use').getAttribute('href'),'#m-trash')
assert.equal(await p.locator('#connect + #openFlash + #openStats').count(),1)
assert.equal(await p.locator('#statsTable thead').count(),0)
await p.setViewportSize({width:360,height:420})
const layout = () => p.locator('.stats-scroll').evaluate(el => {
  const {x,y,width,height} = el.getBoundingClientRect()
  return [x,y,width,height,el.scrollTop,el.innerText]
})
await p.evaluate(()=>{
  document.querySelector('.stats-scroll').scrollTop=50
  window.readDelay = new Promise(resolve=>{window.finishRead=resolve})
})
const beforeRead=await layout()
assert(beforeRead[4]>0)
await p.locator('#statsRead').click()
await p.waitForSelector('#statsRead[aria-busy=true]')
assert.deepEqual(await layout(),beforeRead)
await p.evaluate(()=>window.finishRead())
await p.waitForSelector('#statsRead:enabled')
assert.deepEqual(await layout(),beforeRead)
await p.setViewportSize({width:720,height:760})
assert(await p.locator('#statsStatus').isHidden())
assert.equal(await p.locator('#statsTable tbody th').first().evaluate(el=>getComputedStyle(el).textTransform),'uppercase')
const [download]=await Promise.all([p.waitForEvent('download'),p.locator('#statsExport').click()])
const backup=JSON.parse(readFileSync(await download.path()))
assert.equal(backup.stats.plucks,70000)
const upload=async plucks=>{
  backup.stats.plucks=plucks
  await p.locator('#statsFile').setInputFiles({name:'stats.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(backup))})
}
await upload(-1)
await p.getByText(/Invalid values reset/).waitFor()
assert.equal(await p.locator('#statsTable tbody tr').first().locator('td').last().textContent(),'0')
await upload(3250000000)
await p.waitForSelector('#statsApply:enabled')
assert.equal(await p.evaluate(()=>window.commands),undefined)
await p.locator('#statsApply').click()
await p.getByText('Stats restored and verified.').waitFor()
assert.equal(await p.evaluate(()=>window.commands),17)
assert.equal(await p.locator('#statsTable tbody td').first().textContent(),'3,250,000,000')
await p.evaluate(()=>window.legacy=true)
await p.locator('#statsRead').click()
await p.getByText(/Saved counters only/).waitFor()
assert.equal(await p.locator('#statsTable tbody td').first().textContent(),'16,843,009')
await upload(77)
await p.waitForSelector('#statsActions')
assert(await p.locator('#statsApply').isDisabled())
assert.equal(await p.evaluate(()=>window.commands),17)
if(process.argv[3]){
  await p.keyboard.press('Escape')
  await p.evaluate(()=>{
    window.legacy=false
    const stats=Array(60).fill(0)
    stats[0]=33
    localStorage.setItem('valedoom-pref-stats-VDS1',JSON.stringify(stats))
    // FX was selected on this emulator after a Main Menu build was loaded.
    localStorage.setItem('valedoom-pref-settings-VDF1',JSON.stringify([4,0xa1,0,0]))
  })
  await p.locator('#file').setInputFiles(process.argv[3])
  await p.waitForSelector('#paraDial:enabled')
  await p.locator('#connect').click()
  await p.waitForSelector('#connect:enabled')
  await p.evaluate(()=>{
    window.live=true
    window.writes=0
    window.remote=Array(16).fill(0)
    remote[15]=2
    remote[0]=10
  })
  await p.locator('#connect').click()
  await p.waitForSelector('#openStats:enabled')
  await p.waitForFunction(()=>window.ping)
  assert.deepEqual(await p.evaluate(()=>[profile()[0],profile()[15],writes]),[33,4,0])
  await p.locator('#openStats').click()
  await p.waitForSelector('#statsExport:enabled')
  assert(await p.locator('#statsReset').isDisabled())
  assert(await p.locator('#statsStatus').isHidden())
  assert.equal(await p.locator('#statsDialog [role=tab], #statsDialog .drawer').count(),0)
  assert.deepEqual(await p.locator('.stats-scroll caption:visible').allTextContents(),
    ['Stats','Pedal','Gameplay','Jukebox','Controls'])
  await p.locator('#dataControls').scrollIntoViewIfNeeded()
  assert(await p.locator('.stats-scroll').evaluate(el=>el.scrollTop>0 && el.scrollWidth===el.clientWidth))
  assert.deepEqual(await p.locator('#dataControls kbd').allTextContents(),
    ['E2','G#2','A#2','A2','D3','C#3','D#3','C3','G3','C4'])
  const [exported]=await Promise.all([p.waitForEvent('download'),p.locator('#statsExport').click()])
  const data=JSON.parse(readFileSync(await exported.path()))
  assert.equal(data.version,2)
  assert.equal(data.settings.effect,'BFG Rhythm')
  assert.equal(data.settings.bootEntry,'Guitar FX')
  assert.equal(data.settings.fire,40)
  data.settings.effect='Unknown'
  data.settings.bootEntry='Tuner'
  data.settings.fire=42
  await p.locator('#statsFile').setInputFiles({name:'data.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(data))})
  await p.getByText(/Invalid values reset/).waitFor()
  assert.equal(await p.locator('#dataControls .changed kbd').textContent(),'F#2')
  await p.locator('#statsApply').click()
  await p.getByText(/Data verified/).waitFor()
  assert.deepEqual(await p.evaluate(()=>[remote[15],notes[0]]),[0x800001,42])
  await p.evaluate(()=>window.v4=true)
  await p.locator('#statsRead').click()
  await p.waitForSelector('#statsReset:enabled')
  await p.locator('#statsReset').click()
  await p.keyboard.press('Escape')
  assert.equal(await p.evaluate(()=>writes),1)
  await p.locator('#statsReset').click()
  await p.evaluate(()=>remote[0]++)
  await p.locator('#statsResetDialog .primary').click()
  await p.getByText(/Pedal or data changed/).waitFor()
  assert.equal(await p.evaluate(()=>writes),1)
  await p.locator('#statsRead').click()
  await p.waitForSelector('#statsReset:enabled')
  await p.locator('#statsReset').click()
  await p.locator('#statsResetDialog .primary').click()
  await p.getByText('Pedal data reset.').waitFor()
  assert.deepEqual(await p.evaluate(()=>[remote[0],remote[15],notes[0],writes]),[0,1,40,2])
  assert.deepEqual(await p.evaluate(()=>[profile()[0],profile()[15]]),[33,4])
  await p.emulateMedia({reducedMotion:'no-preference'})
  const closingHeights=await p.locator('#statsDialog').evaluate(async dialog=>{
    const heights=[dialog.offsetHeight]
    dialog.close()
    for(let i=0;i<5;i++){
      await new Promise(resolve=>requestAnimationFrame(resolve))
      if(dialog.offsetHeight) heights.push(dialog.offsetHeight)
    }
    return heights
  })
  assert.equal(new Set(closingHeights).size,1)
  await p.emulateMedia({reducedMotion:'reduce'})
}
await p.evaluate(()=>window.unplugged=true)
await p.waitForSelector('#openStats:disabled')
await p.waitForSelector('#statsDialog',{state:'hidden'})
if(process.argv[3])assert.deepEqual(await p.evaluate(()=>[profile()[0],profile()[15]]),[33,4])
assert.deepEqual(errors,[])
const portsPage=await b.newPage()
await portsPage.goto(process.argv[2])
assert(await portsPage.evaluate(async()=>{
  class Port extends EventTarget{
    state='connected'
    name='OpenGP5'
    async open(){}
    async close(){}
    send(){this.sent=true}
  }
  const input=new Port(), output=new Port()
  Object.defineProperty(navigator,'requestMIDIAccess',{value:async()=>({
    inputs:new Map([[0,input]]),outputs:new Map([[0,output]])
  })})
  const {webMidiPorts}=await import('./vendor/webmidi.js')
  const ports=await webMidiPorts()
  for(const port of [input,output]){
    const link=await ports.open('OpenGP5')
    const pending=link.recv(10000)
    port.state='disconnected'
    port.dispatchEvent(new Event('statechange'))
    port.state='connected'
    try { await link.send([1]); return false; } catch { /* Disconnected ports must reject writes. */ }
    if(await pending!==null || output.sent)return false
    await link.close()
  }
  await ports.disconnect()
  return true
}))
} finally {await b.close()}
