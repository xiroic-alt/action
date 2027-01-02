<template>
  <div class="joinPage" :style="{backgroundColor: dark ? '#151515' : '#F7F3EB'}">
    <div class="joinBar">
      <text class="joinBtn" :style="chip" @click="closeView">{{ result ? '取消拼图' : '返回' }}</text>
      <text class="joinTitle" :style="ink">{{ result ? '拼图预览' : '待发图片' }}</text>
      <text class="joinCount" :style="ink">{{ result ? images.length + ' 张  ·  ' + result.width + ' × ' + result.height : (selected + 1) + ' / ' + images.length }}</text>
      <template v-if="result">
        <text class="joinBtn" :style="chip" @click="saveAlbum">保存到相册</text>
        <text class="joinBtn joinPrimary" @click="accept">使用长图</text>
      </template>
      <template v-else-if="!working">
        <text v-if="images.length > 1" class="joinBtn" :style="chip" @click="step(-1)">上一张</text>
        <text v-if="images.length > 1" class="joinBtn" :style="chip" @click="step(1)">下一张</text>
        <text v-if="selected > 0" class="joinBtn" :style="chip" @click="move(-1)">前移</text>
        <text v-if="selected + 1 < images.length" class="joinBtn" :style="chip" @click="move(1)">后移</text>
        <text class="joinBtn joinRemove" @click="remove">移除</text>
        <text v-if="images.length > 1" class="joinBtn joinPrimary" @click="compose">拼图</text>
      </template>
    </div>
    <div v-if="working" class="joinStage"><text class="joinMessage">正在合成 {{ images.length }} 张扫描图…</text></div>
    <scroller v-else-if="result && enlarged" class="joinStage" scrollDirection="vertical">
      <image :src="result.uri" :style="{width:'936px',height:Math.ceil(result.height*936/result.width)+'px'}" resize="contain" @click="enlarged=false" />
    </scroller>
    <div v-else class="joinStage" @click="toggleSize">
      <image :key="shown" :src="shown" style="width:936px;height:176px;" resize="contain" />
    </div>
    <text class="joinCaption" :style="{color: error ? (dark ? '#FFACA8' : '#A12323') : (dark ? '#CEC7BC' : '#655F56')}">{{ error || (working ? '保留原图尺寸和顺序' : result ? (enlarged ? '上下滑动浏览 · 点图看全图' : '从上到下按顺序合成 · 点图铺满宽度 · 原图已保留') : '前移或后移调整顺序 · 移除只影响待发区') }}</text>
  </div>
</template>
<script lang="ts">
import { joinScans } from '../lib/collage';
export default {
  name: 'CollageView',
  props: { images: { type:Array, required:true }, start:{type:Number,default:0}, auto:{type:Boolean,default:false}, dark:{type:Boolean,default:false} },
  data() { return { selected: this.start, result: null as null | ReturnType<typeof joinScans>, working:false, error:'', enlarged:false, delay:null as any, saved:false }; },
  computed: {
    shown():string { return this.result ? this.result.uri : this.images[this.selected]; },
    ink():any { return {color:this.dark?'#F2EFE9':'#201B16'}; },
    chip():any { return {backgroundColor:this.dark?'#32314C':'#E5E3FB',color:this.dark?'#DAD7FF':'#383699'}; },
  },
  mounted(){ if(this.auto) this.compose(); },
  beforeDestroy(){ clearTimeout(this.delay); this.dropPreview(); },
  methods:{
    step(by:number){ this.selected=(this.selected+this.images.length+by)%this.images.length; this.error=''; },
    move(by:number){
      const to=this.selected+by;
      if(to<0 || to>=this.images.length) return;
      const list=this.images.slice(); list.splice(to,0,list.splice(this.selected,1)[0]);
      this.selected=to; this.error=''; this.$emit('change',list);
    },
    remove(){
      const list=this.images.slice(); list.splice(this.selected,1);
      this.selected=Math.max(0,Math.min(this.selected,list.length-1)); this.error='';
      this.$emit('change',list); if(!list.length) this.$emit('close');
    },
    compose(){
      if(this.working || this.result) return;
      this.working=true; this.error='';
      this.delay=setTimeout(()=>{
        try { this.result=joinScans(this.images.slice()); }
        catch(e:any) { this.error=e.message || '拼图失败，原图已保留'; }
        finally { this.working=false; }
      },60);
    },
    toggleSize(){if(this.result && this.result.height*936>176*this.result.width) this.enlarged=true;},
    saveAlbum(){
      if(!this.result || this.saved) return;
      try {
        const fs=(globalThis as any).require('fs'); fs.mkdirSync('/userdisk/Pictures',{recursive:true});
        const dest='/userdisk/Pictures/penchat_joined_'+Date.now()+'.png';
        fs.copyFileSync(this.result.uri,dest);
        if(!fs.statSync(dest)?.size || fs.statSync(dest).size!==fs.statSync(this.result.uri)?.size) throw new Error();
        this.saved=true; this.error=''; this.$emit('saved');
      } catch { this.error='相册保存失败，仍可使用长图'; }
    },
    dropPreview(){
      const uri=this.result?.uri;
      if(uri && /^data:\/\/scans\/joined_\d+_\d+\.png$/.test(uri)) {
        try { (globalThis as any).require('fs').unlinkSync(uri); } catch {}
      }
      this.result=null; this.enlarged=false; this.saved=false;
    },
    closeView(){ if(this.result){ this.dropPreview(); this.error=''; } else this.$emit('close'); },
    accept(){ if(this.result){const uri=this.result.uri; this.result=null; this.$emit('accept',uri);} },
  }
};
</script>
<style>
.joinPage { width:960px; height:266px; padding:0 12px; }
.joinBar { flex-direction:row; align-items:center; height:56px; }
.joinTitle { font-size:18px; font-weight:700; margin-left:10px; }
.joinCount { flex:1; font-size:15px; margin-left:12px; }
.joinBtn { font-size:16px; font-weight:700; line-height:44px; height:44px; border-radius:22px; padding:0 16px; margin-right:6px; }
.joinPrimary { color:#FFFFFF; background-color:#514CC4; }
.joinRemove { color:#A1252A; background-color:#FCE4E3; }
.joinStage { width:936px; height:176px; background-color:#FFFFFF; align-items:center; justify-content:center; border-radius:12px; overflow:hidden; }
.joinMessage { font-size:18px; color:#353150; }
.joinCaption { font-size:14px; line-height:32px; height:32px; text-align:center; }
</style>
