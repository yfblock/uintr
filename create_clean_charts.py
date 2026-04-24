#!/usr/bin/env python3
"""
UINTR性能图表生成器 - 清洁版本
使用英文标签，避免中文字体问题
"""

import matplotlib.pyplot as plt
import numpy as np
import pandas as pd

# 设置matplotlib使用无衬线字体
plt.rcParams['font.family'] = 'sans-serif'
plt.rcParams['font.sans-serif'] = ['Arial', 'DejaVu Sans', 'Liberation Sans']

# 测试数据
data = {
    'Method': ['UINTR Basic', 'UINTR Toggle', 'unix_socket', 'futex', 'pipe', 'eventfd'],
    'Latency_ns': [0.7, 0.4, 1109.2, 1368.1, 1895.1, 2114.3],
    'Throughput_Mops': [1395.95, 2773.85, 0.90, 0.73, 0.53, 0.47],
    'Category': ['UINTR', 'UINTR', 'Traditional', 'Traditional', 'Traditional', 'Traditional'],
    'Speedup': [1909.9, 3795.0, 0.81, 1.0, 0.72, 0.65]
}

df = pd.DataFrame(data)

def create_main_comparison():
    """创建主要对比图表"""
    fig, ((ax1, ax2), (ax3, ax4)) = plt.subplots(2, 2, figsize=(16, 12))
    
    # 颜色设置
    uintr_color = '#FF4444'
    traditional_color = '#4488CC'
    colors = [uintr_color if cat == 'UINTR' else traditional_color for cat in df['Category']]
    
    # 1. 延迟对比（对数尺度）
    bars1 = ax1.bar(df['Method'], df['Latency_ns'], color=colors, alpha=0.8, edgecolor='black', linewidth=0.5)
    ax1.set_yscale('log')
    ax1.set_title('Latency Comparison (Log Scale)', fontsize=16, fontweight='bold', pad=20)
    ax1.set_ylabel('Latency (nanoseconds)', fontsize=12, fontweight='bold')
    ax1.tick_params(axis='x', rotation=45, labelsize=10)
    ax1.grid(True, alpha=0.3)
    
    # 添加数值标签
    for bar, value in zip(bars1, df['Latency_ns']):
        height = bar.get_height()
        ax1.text(bar.get_x() + bar.get_width()/2., height * 1.3,
                f'{value:.1f} ns', ha='center', va='bottom', 
                fontsize=10, fontweight='bold', 
                bbox=dict(boxstyle='round,pad=0.2', facecolor='white', alpha=0.8))
    
    # 2. 吞吐量对比（对数尺度）
    bars2 = ax2.bar(df['Method'], df['Throughput_Mops'], color=colors, alpha=0.8, edgecolor='black', linewidth=0.5)
    ax2.set_yscale('log')
    ax2.set_title('Throughput Comparison (Log Scale)', fontsize=16, fontweight='bold', pad=20)
    ax2.set_ylabel('Throughput (Million ops/sec)', fontsize=12, fontweight='bold')
    ax2.tick_params(axis='x', rotation=45, labelsize=10)
    ax2.grid(True, alpha=0.3)
    
    # 添加数值标签
    for bar, value in zip(bars2, df['Throughput_Mops']):
        height = bar.get_height()
        label = f'{value:.0f}' if value > 10 else f'{value:.2f}'
        ax2.text(bar.get_x() + bar.get_width()/2., height * 1.3,
                f'{label} Mops/s', ha='center', va='bottom', 
                fontsize=10, fontweight='bold',
                bbox=dict(boxstyle='round,pad=0.2', facecolor='white', alpha=0.8))
    
    # 3. 加速比对比
    speedup_data = df[df['Method'] != 'futex']
    speedup_colors = [colors[i] for i in range(len(colors)) if df.iloc[i]['Method'] != 'futex']
    
    bars3 = ax3.bar(speedup_data['Method'], speedup_data['Speedup'], 
                   color=speedup_colors, alpha=0.8, edgecolor='black', linewidth=0.5)
    ax3.set_title('Performance Speedup vs Futex', fontsize=16, fontweight='bold', pad=20)
    ax3.set_ylabel('Speedup Factor (x)', fontsize=12, fontweight='bold')
    ax3.tick_params(axis='x', rotation=45, labelsize=10)
    ax3.axhline(y=1, color='red', linestyle='--', alpha=0.7, linewidth=2, label='Futex Baseline')
    ax3.grid(True, alpha=0.3)
    
    # 添加数值标签
    for bar, value in zip(bars3, speedup_data['Speedup']):
        height = bar.get_height()
        label = f'{value:.0f}x' if value > 10 else f'{value:.1f}x'
        ax3.text(bar.get_x() + bar.get_width()/2., height + max(speedup_data['Speedup'])*0.03,
                label, ha='center', va='bottom', 
                fontsize=11, fontweight='bold',
                bbox=dict(boxstyle='round,pad=0.2', facecolor='white', alpha=0.8))
    
    ax3.legend(fontsize=10)
    
    # 4. 分类对比
    uintr_data = df[df['Category'] == 'UINTR']
    traditional_data = df[df['Category'] == 'Traditional']
    
    x_uintr = np.arange(len(uintr_data))
    x_trad = np.arange(len(traditional_data)) + len(uintr_data) + 0.5
    
    bars4_uintr = ax4.bar(x_uintr, uintr_data['Latency_ns'], 
                         color=uintr_color, alpha=0.8, label='UINTR', 
                         edgecolor='black', linewidth=0.5)
    bars4_trad = ax4.bar(x_trad, traditional_data['Latency_ns'], 
                        color=traditional_color, alpha=0.8, label='Traditional IPC',
                        edgecolor='black', linewidth=0.5)
    
    ax4.set_yscale('log')
    ax4.set_title('UINTR vs Traditional IPC', fontsize=16, fontweight='bold', pad=20)
    ax4.set_ylabel('Latency (nanoseconds, Log Scale)', fontsize=12, fontweight='bold')
    ax4.set_xticks(list(x_uintr) + list(x_trad))
    ax4.set_xticklabels(list(uintr_data['Method']) + list(traditional_data['Method']), 
                       rotation=45, ha='right', fontsize=10)
    ax4.legend(fontsize=10)
    ax4.grid(True, alpha=0.3)
    
    # 添加分组标签
    for bars, data in [(bars4_uintr, uintr_data), (bars4_trad, traditional_data)]:
        for bar, value in zip(bars, data['Latency_ns']):
            height = bar.get_height()
            ax4.text(bar.get_x() + bar.get_width()/2., height * 1.2,
                    f'{value:.1f}', ha='center', va='bottom', 
                    fontsize=9, fontweight='bold')
    
    plt.suptitle('Intel Core Ultra X7 358H - UINTR Performance Analysis', 
                fontsize=18, fontweight='bold', y=0.95)
    plt.tight_layout(rect=[0, 0.03, 1, 0.93])
    plt.savefig('uintr_performance_clean.png', dpi=300, bbox_inches='tight', 
                facecolor='white', edgecolor='none')
    plt.show()
    
    print("✓ Clean performance chart saved as uintr_performance_clean.png")

def create_summary_chart():
    """创建摘要图表"""
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(16, 8))
    
    # 颜色设置
    uintr_color = '#FF4444'
    traditional_color = '#4488CC'
    colors = [uintr_color if cat == 'UINTR' else traditional_color for cat in df['Category']]
    
    # 1. 延迟对比
    bars1 = ax1.bar(df['Method'], df['Latency_ns'], color=colors, alpha=0.8, 
                   edgecolor='black', linewidth=0.5)
    ax1.set_yscale('log')
    ax1.set_title('Latency Comparison', fontsize=18, fontweight='bold', pad=20)
    ax1.set_ylabel('Latency (nanoseconds)', fontsize=14, fontweight='bold')
    ax1.tick_params(axis='x', rotation=45, labelsize=12)
    ax1.grid(True, alpha=0.3)
    
    # 添加数值标签
    for bar, value in zip(bars1, df['Latency_ns']):
        height = bar.get_height()
        ax1.text(bar.get_x() + bar.get_width()/2., height * 1.5,
                f'{value:.1f} ns', ha='center', va='bottom', 
                fontsize=12, fontweight='bold',
                bbox=dict(boxstyle='round,pad=0.3', facecolor='white', alpha=0.9))
    
    # 2. 加速比
    speedup_data = df[df['Method'] != 'futex']
    speedup_colors = [colors[i] for i in range(len(colors)) if df.iloc[i]['Method'] != 'futex']
    
    bars2 = ax2.bar(speedup_data['Method'], speedup_data['Speedup'], 
                   color=speedup_colors, alpha=0.8, edgecolor='black', linewidth=0.5)
    ax2.set_title('Speedup vs Futex', fontsize=18, fontweight='bold', pad=20)
    ax2.set_ylabel('Speedup Factor (x)', fontsize=14, fontweight='bold')
    ax2.tick_params(axis='x', rotation=45, labelsize=12)
    ax2.axhline(y=1, color='red', linestyle='--', alpha=0.7, linewidth=2)
    ax2.grid(True, alpha=0.3)
    
    # 添加数值标签
    for bar, value in zip(bars2, speedup_data['Speedup']):
        height = bar.get_height()
        label = f'{value:.0f}x' if value > 10 else f'{value:.1f}x'
        ax2.text(bar.get_x() + bar.get_width()/2., height + max(speedup_data['Speedup'])*0.05,
                label, ha='center', va='bottom', 
                fontsize=12, fontweight='bold',
                bbox=dict(boxstyle='round,pad=0.3', facecolor='white', alpha=0.9))
    
    # 添加图例
    from matplotlib.patches import Patch
    legend_elements = [Patch(facecolor=uintr_color, alpha=0.8, label='UINTR'),
                      Patch(facecolor=traditional_color, alpha=0.8, label='Traditional IPC')]
    ax1.legend(handles=legend_elements, loc='upper right', fontsize=12)
    ax2.legend(handles=legend_elements, loc='upper right', fontsize=12)
    
    plt.suptitle('UINTR Performance Summary - Intel Core Ultra X7 358H', 
                fontsize=20, fontweight='bold', y=0.95)
    plt.tight_layout(rect=[0, 0.03, 1, 0.92])
    plt.savefig('uintr_summary_clean.png', dpi=300, bbox_inches='tight',
                facecolor='white', edgecolor='none')
    plt.show()
    
    print("✓ Clean summary chart saved as uintr_summary_clean.png")

def save_clean_data():
    """保存清洁数据"""
    df.to_csv('uintr_data_clean.csv', index=False)
    print("✓ Clean data saved as uintr_data_clean.csv")

def print_results():
    """打印结果摘要"""
    print("\n" + "="*70)
    print("          UINTR Performance Test Results")
    print("="*70)
    print(f"{'Method':<15} {'Latency':<12} {'Throughput':<15} {'Speedup':<10}")
    print("-"*70)
    
    for _, row in df.iterrows():
        speedup = f"{row['Speedup']:.0f}x" if row['Speedup'] != 1.0 else "Baseline"
        throughput = f"{row['Throughput_Mops']:.0f}" if row['Throughput_Mops'] > 10 else f"{row['Throughput_Mops']:.2f}"
        print(f"{row['Method']:<15} {row['Latency_ns']:<8.1f} ns  {throughput:<11} Mops/s  {speedup:<10}")
    
    print("="*70)
    print("Key Results:")
    print(f"• UINTR Basic: {df[df['Method']=='UINTR Basic']['Latency_ns'].iloc[0]:.1f} ns latency")
    print(f"• Max Speedup: {df['Speedup'].max():.0f}x faster than futex")
    print(f"• Peak Throughput: {df['Throughput_Mops'].max():.0f} Million ops/sec")
    print("="*70)

def main():
    """主函数"""
    print("🎨 Generating Clean UINTR Performance Charts...")
    print("=" * 50)
    
    try:
        save_clean_data()
        create_summary_chart()
        create_main_comparison()
        print_results()
        
        print("\n" + "=" * 50)
        print("🎉 Clean charts generated successfully!")
        print("\nFiles created:")
        print("📊 uintr_summary_clean.png")
        print("📊 uintr_performance_clean.png") 
        print("📋 uintr_data_clean.csv")
        
    except Exception as e:
        print(f"❌ Error: {e}")
        return 1
    
    return 0

if __name__ == "__main__":
    exit(main())